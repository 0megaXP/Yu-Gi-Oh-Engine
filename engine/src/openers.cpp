// How the ways to start a turn hold up against the opponent's hand traps (Searcher::check_openers).
//
// The search and the turn planner score a line by the board it ends on. The planner plays the
// opponent as passing, and the search's best line is mostly one they didn't answer, so a line that
// spends a card for a strong board and has nothing left when that one play is stopped looks as good
// as one that keeps a second play (Filippo, 8 Dec: going first, Elfnote Regina's quick Summon
// discarding Elfnote Lucina, where Lucina Special Summons herself for free and keeps Regina as a
// second play, which can also dodge a Veiler on Lucina). Here each opener gets its own planned line;
// then each hand trap the opponent may hold hits it at each point it can, `me` plays on as well as a
// few tries find, and the worst hit is what that hand trap costs the opener.
#include "search.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <thread>

#include "carddb.h"
#include "pieces.h"
#include "workers.h"

namespace ygoe {

namespace {

bool pass_kind(OptKind k) { return k == OptKind::Pass || k == OptKind::No; }

size_t pass_index(const Decision& d) {
	for(size_t i = 0; i < d.options.size(); ++i)
		if(pass_kind(d.options[i].kind))
			return i;
	return SIZE_MAX;
}

// the index just after `me`'s first real play in `t` (first_action's step)
size_t after_first_action(const Trajectory& t, uint8_t me) {
	for(size_t k = 0; k < t.steps.size(); ++k) {
		const Step& s = t.steps[k];
		if(s.player != me || s.minor || step_pass(s))
			continue;
		if(s.type == DecisionType::Idle || s.type == DecisionType::Chain || s.type == DecisionType::Battle ||
		   s.type == DecisionType::EffectYesNo)
			return k + 1;
	}
	return 0;
}

// `me`'s first real play in `t` (first_action's step), or null
const Step* first_action_step(const Trajectory& t, uint8_t me) {
	const size_t k = after_first_action(t, me);
	return k ? &t.steps[k - 1] : nullptr;
}

constexpr size_t kPoints = 4;    // where each hand trap is tried, at most
constexpr size_t kBranches = 2;  // their first choice after activating it (a target), at most
constexpr int kReplies = 4;      // `me`'s tries at playing on after the hit

}  // namespace

std::vector<OpenerStart> Searcher::list_openers(const RootState& root, uint8_t me, const SearchConfig& cfg) {
	std::vector<OpenerStart> out;
	Duel d(db_, scripts_);
	d.set_declare_pool(pool_);
	if(!d.replay(root.setup, root.history))
		return out;
	const uint32_t turn = d.turn();
	Trajectory prefix;
	bool first = true;
	for(int guard = 0; guard < 80 && !d.ended() && d.turn() == turn; ++guard) {
		const Decision dec = d.decision();
		if(dec.options.empty())
			break;
		const bool collect = dec.player == me && !dec.minor && dec.options.size() > 1 &&
		                     (dec.type == DecisionType::Idle || (dec.type == DecisionType::Chain && first));
		if(collect) {
			for(const auto& o : dec.options) {
				if(pass_kind(o.kind) || o.kind == OptKind::ToBattle || o.kind == OptKind::ToMain2 || o.kind == OptKind::ToEnd ||
				   o.kind == OptKind::Reposition || hand_trap_summon_factor(eval_, d, dec, o) < 0.5)
					continue;
				// A hand trap of its own, used on its own turn with nothing of the opponent's to answer
				// (Mulcharmy Fuwalos in its own Draw Phase), throws the card away: not a way to start.
				// (the deck's own engine cards with a quick effect from the hand, Elfnote Regina, are its combo)
				if(o.kind == OptKind::Activate && o.code && eval_.role(me, o.code).hand_trap && !eval_.role(me, o.code).engine &&
				   d.chain_last_player() != 1 - me)
					continue;
				if(std::any_of(out.begin(), out.end(), [&](const OpenerStart& s) { return s.label == o.label; }))
					continue;
				OpenerStart st;
				st.label = o.label;
				st.prefix = prefix;
				st.prefix.steps.push_back(make_step(dec, o));
				st.prefix.responses.push_back(o.response);
				st.prior = option_weight(d, dec, o, me, cfg, 0);
				out.push_back(std::move(st));
			}
			if(dec.type == DecisionType::Idle)
				break;
		}
		first = false;
		size_t pick = (dec.minor || dec.options.size() == 1) ? 0 : pass_index(dec);
		if(pick == SIZE_MAX)
			break;  // a choice that can't be passed before Main Phase 1: no more openers to collect
		const Option& o = dec.options[pick];
		prefix.steps.push_back(make_step(dec, o));
		prefix.responses.push_back(o.response);
		if(!d.respond(o.response))
			break;
	}
	std::stable_sort(out.begin(), out.end(), [](const OpenerStart& a, const OpenerStart& b) { return a.prior > b.prior; });
	return out;
}

bool Searcher::plan_opener(const RootState& root, Trajectory& line, size_t keep, uint8_t me, const SearchConfig& cfg, double seconds,
                           int restarts) {
	if(keep > line.steps.size() || line.steps.size() != line.responses.size() || seconds <= 0)
		return false;
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
	uint32_t root_turn = 0;
	{
		Duel d(db_, scripts_);
		d.set_declare_pool(pool_);
		if(!d.replay(root.setup, root.history))
			return false;
		root_turn = d.turn();
	}
	(void)root_turn;
	// Starting lines for the planner: the line's own (if it has steps past the opener), and the best
	// few different lines of a search from just after the opener. The planner climbs from each and the
	// best end is kept: it settles where its start leads, so one start alone is a gamble.
	std::vector<Trajectory> starts;
	if(line.steps.size() > keep)
		starts.push_back(line);
	RootState r = root;
	r.history.insert(r.history.end(), line.responses.begin(), line.responses.begin() + static_cast<long>(keep));
	const double search_share = 0.35;  // the rest to the planner, whose passes do most of the work
	{
		SearchConfig sc = cfg;
		sc.seed = cfg.seed + 1;
		sc.seconds = std::max(0.05, seconds * search_share);
		sc.iterations = std::max(60, cfg.iterations / 3);
		auto so = run({r}, me, sc);
		std::vector<const Trajectory*> found;
		for(const auto& m : so.moves)
			for(const auto& t : m.best)
				if(t.steps.size() == t.responses.size())
					found.push_back(&t);
		std::sort(found.begin(), found.end(), [](const Trajectory* a, const Trajectory* b) { return a->reward > b->reward; });
		std::vector<std::string> firsts;
		int added = 0;
		for(const Trajectory* top : found) {
			if(added >= std::max(1, restarts) + 1)
				break;
			const std::string f = first_action(*top, me);
			if(std::find(firsts.begin(), firsts.end(), f) != firsts.end())
				continue;  // different lines: a different next play each
			firsts.push_back(f);
			Trajectory t;
			t.root = line.root;
			t.steps.assign(line.steps.begin(), line.steps.begin() + static_cast<long>(keep));
			t.responses.assign(line.responses.begin(), line.responses.begin() + static_cast<long>(keep));
			t.steps.insert(t.steps.end(), top->steps.begin(), top->steps.end());
			t.responses.insert(t.responses.end(), top->responses.begin(), top->responses.end());
			t.reward = top->reward;
			starts.push_back(std::move(t));
			++added;
		}
	}
	if(starts.empty())
		return false;
	// the deck's combo pieces, put in different orders (the puzzle), tried from the first start
	std::vector<std::vector<std::string>> arrangements;
	if(cfg.guide) {
		Duel d(db_, scripts_);
		d.set_declare_pool(pool_);
		if(d.replay(r.setup, r.history)) {
			std::mt19937_64 prng(0xA77A9ull + cfg.seed);
			arrangements = cfg.guide->arrangements(resources_of(db_, d.board(), me), prng, 20);
		}
	}
	Trajectory best;
	bool have = false;
	for(size_t i = 0; i < starts.size() && !(cfg.cancel && cfg.cancel->load()); ++i) {
		const double left = seconds - elapsed();
		if(left <= 0.02 && have)
			break;
		const double share = std::max(0.05, left / static_cast<double>(starts.size() - i));
		Trajectory t = std::move(starts[i]);
		const bool puzzle = i == 0 && !arrangements.empty();
		improve_line(root, t, me, cfg, share, puzzle ? &arrangements : nullptr, puzzle ? share * 0.3 : 0, keep);
		// Part of the bot's cleanup of its own lines (live.cpp): Summons that add nothing taken out
		// (11 Dec, Filippo: hand traps Normal Summoned for no reason), Sets after the other plays (10 Dec:
		// a Set before Pot of Desires or a search commits a zone and a card before seeing what they bring),
		// Summons where they're needed. (Not drop_idle_plays: judged on one sample it trimmed Angelechy
		// Brilliant Move + Foolish Burial Goods's combo back to a pass, the end a hair better there.)
		drop_idle_summons(root, t, me, cfg.horizon_turns);
		defer_sets(root, t, me, cfg.horizon_turns);
		defer_summons(root, t, me, cfg.horizon_turns);
		if(t.steps.size() > keep && (!have || t.reward > best.reward)) {
			best = std::move(t);
			have = true;
		}
	}
	if(!have)
		return false;
	line = std::move(best);
	return true;
}

std::vector<OpenerCheck> Searcher::check_openers(const std::vector<RootState>& roots, uint8_t me, const SearchConfig& cfg,
                                                 const std::vector<Trajectory>& seeds, double seconds, int max_openers) {
	std::vector<OpenerCheck> result;
	if(roots.empty() || seconds <= 0 || max_openers < 2)
		return result;
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
	auto stopped = [&] { return elapsed() > seconds || (cfg.cancel && cfg.cancel->load()); };
	static const bool dbg = std::getenv("YGOE_PLAN_DEBUG") != nullptr;
	const uint8_t opp = static_cast<uint8_t>(1 - me);
	// a line whose first play is one of its own hand traps, answering nothing of theirs (see list_openers)
	auto wasted_trap = [&](const Trajectory& t) {
		if(bounced_back(t, me) || set_then_activated(t, me, db_))
			return true;
		const Step* s = first_action_step(t, me);
		// (a hand trap Set face-down is thrown away too)
		// (nor a first play answering the opponent: the lines judged here have them pass)
		return s && (s->answer || (s->code && (step_is(*s, OptKind::Activate, "Activate ") || step_is(*s, OptKind::MSet, "Set ")) &&
		                           eval_.role(me, s->code).hand_trap && !eval_.role(me, s->code).engine));
	};
	unsigned threads = cfg.threads > 0 ? static_cast<unsigned>(cfg.threads) : std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
	if(const char* e = std::getenv("YGOE_THREADS"))
		threads = static_cast<unsigned>(std::max(1, std::atoi(e)));

	// 1. The hand traps in their sampled hands: the chance each is the one they hold.
	uint32_t root_turn = 0;
	std::map<uint32_t, double> chance;   // script id -> share of the samples
	std::map<uint32_t, size_t> holder;   // script id -> a sample whose hand holds it
	int samples = 0, with_any = 0;
	{
		Duel d(db_, scripts_);
		d.set_declare_pool(pool_);
		for(size_t i = 0; i < roots.size(); ++i) {
			if(!d.replay(roots[i].setup, roots[i].history)) {
				if(i == 0)
					return result;
				continue;
			}
			if(i == 0)
				root_turn = d.turn();
			++samples;
			std::set<uint32_t> traps;
			const Board b = d.board();
			for(const auto& c : b.hand[opp])
				if(c.code && eval_.role(opp, c.code).hand_trap)
					traps.insert(db_.script_id(c.code));
			if(traps.empty())
				continue;
			++with_any;
			for(uint32_t sid : traps) {
				chance[sid] += 1.0 / static_cast<double>(traps.size());
				holder.emplace(sid, i);
			}
		}
	}
	if(!with_any || !samples) {
		if(dbg)
			std::fprintf(stderr, "openers: no hand trap in %d sampled hands of theirs\n", samples);
		return result;
	}
	for(auto& [sid, c] : chance)
		c /= samples;
	const uint32_t last_turn = root_turn + static_cast<uint32_t>(std::max(1, cfg.horizon_turns)) - 1;
	auto score_end = [&](Duel& d) {
		const uint32_t end_turn = last_turn + 1;
		if(d.turn() == end_turn)
			run_out(d, d.turn());
		const uint8_t next = d.turn() >= end_turn ? d.turn_player() : static_cast<uint8_t>(1 - d.turn_player());
		return eval_.evaluate(d.board(), me, next, d.ended(), d.winner()).score;
	};

	// 2. The openers: the search's lines by their first play, then the plays open now and, past this
	// window, in Main Phase 1.
	struct Cand {
		std::string label;
		Trajectory line;
		size_t keep = 0;      // steps up to and including the opener
		bool seeded = false;  // a line from the search
		double prior = 0;
	};
	std::vector<Cand> seeded, open;
	for(const auto& t : seeds) {
		if(t.steps.empty() || t.steps.size() != t.responses.size())
			continue;
		const std::string l = first_action(t, me);
		if(l == "Pass" || wasted_trap(t))
			continue;
		auto it = std::find_if(seeded.begin(), seeded.end(), [&](const Cand& c) { return c.label == l; });
		if(it == seeded.end())
			seeded.push_back({l, t, after_first_action(t, me), true, 0});
		else if(t.reward > it->line.reward)
			it->line = t, it->keep = after_first_action(t, me);
	}
	std::sort(seeded.begin(), seeded.end(), [](const Cand& a, const Cand& b) { return a.line.reward > b.line.reward; });
	for(auto& st : list_openers(roots[0], me, cfg)) {
		auto same = [&](const Cand& c) { return c.label == st.label; };
		if(std::any_of(seeded.begin(), seeded.end(), same))
			continue;
		Cand c;
		c.label = st.label;
		c.keep = st.prefix.steps.size();
		c.line = std::move(st.prefix);
		c.prior = st.prior;
		open.push_back(std::move(c));
	}
	std::stable_sort(open.begin(), open.end(), [](const Cand& a, const Cand& b) { return a.prior > b.prior; });
	std::vector<Cand> cands;
	const size_t cap = static_cast<size_t>(max_openers);
	for(size_t i = 0; i < seeded.size() && cands.size() < cap / 2 + 1; ++i)
		cands.push_back(seeded[i]);
	for(size_t i = 0; i < open.size() && cands.size() < cap; ++i)
		cands.push_back(open[i]);
	for(size_t i = cap / 2 + 1; i < seeded.size() && cands.size() < cap; ++i)
		cands.push_back(seeded[i]);
	// A Set opens the turn only when nothing else can (10 Dec, Filippo: Sets after the plays; a line
	// opened by a Set kept it first, as the opener, where defer_sets couldn't move it).
	{
		auto set_first = [&](const Cand& c) {
			const Step* st = first_action_step(c.line, me);
			return st && (st->kind == OptKind::SSet || st->kind == OptKind::MSet);
		};
		if(std::any_of(cands.begin(), cands.end(), [&](const Cand& c) { return !set_first(c); }))
			cands.erase(std::remove_if(cands.begin(), cands.end(), set_first), cands.end());
	}
	if(cands.size() < 2) {
		if(dbg)
			std::fprintf(stderr, "openers: only %zu way(s) to start the turn\n", cands.size());
		return result;
	}

	// 3. A line for each opener, all on the same sample of their hand (it counts in the score).
	{
		const double each = seconds * 0.7 / static_cast<double>(cands.size());  // (most of the time: a hit is judged against the line)
		for(auto& c : cands) {
			if(stopped())
				break;
			c.line.root = 0;
			plan_opener(roots[0], c.line, c.keep, me, cfg, each, 2);
		}
	}

	// (planning can change a seeded line's first play: each line goes by the one it has now)
	{
		std::vector<Cand> merged;
		for(auto& c : cands) {
			if(c.line.steps.size() <= c.keep)
				continue;
			c.label = first_action(c.line, me);
			if(c.label == "Pass" || wasted_trap(c.line))
				continue;
			c.keep = after_first_action(c.line, me);
			auto it = std::find_if(merged.begin(), merged.end(), [&](const Cand& m) { return m.label == c.label; });
			if(it == merged.end())
				merged.push_back(std::move(c));
			else if(c.line.reward > it->line.reward)
				*it = std::move(c);
		}
		cands = std::move(merged);
		if(cands.size() < 2) {
			if(dbg)
				std::fprintf(stderr, "openers: only %zu way(s) to start the turn after planning\n", cands.size());
			return result;
		}
	}

	// 4. Each hand trap against each line: where it can hit (the line followed on a sample whose hand
	// holds it, the opponent passing), then each of those hits and `me` playing on.
	struct Point {
		size_t cand = 0;
		uint32_t sid = 0;
		size_t root = 0;
		Trajectory prefix;  // up to their decision
		size_t act = 0;     // the option activating the hand trap
		size_t at = 0;      // where `me` is in the line
		std::string hit;    // the last play of `me` before it
		bool answers = false;  // on a chain link of `me`'s (else an open window)
	};
	std::map<std::pair<size_t, uint32_t>, double> clean_on;  // (cand, trap) -> the line's end on that sample
	std::vector<Point> points;
	for(size_t c = 0; c < cands.size() && !stopped(); ++c) {
		const Trajectory& line = cands[c].line;
		if(line.steps.size() <= cands[c].keep)
			continue;
		for(const auto& [sid, ch] : chance) {
			const size_t rh = holder.at(sid);
			Duel d(db_, scripts_);
			d.set_declare_pool(pool_);
			if(!d.replay(roots[rh].setup, roots[rh].history))
				continue;
			std::mt19937_64 rng(0x5EED0ull + c * 31 + sid);
			Trajectory f;
			f.root = rh;
			size_t at = 0;
			std::string last_play;
			std::vector<Point> found;
			int steps = 0;
			bool broke = false;
			while(!d.ended() && d.turn() <= last_turn && steps++ < cfg.max_rollout_steps) {
				const Decision dec = d.decision();
				if(dec.options.empty())
					break;
				size_t pick = SIZE_MAX;
				if(dec.player == me) {
					for(size_t k = 0; k < 6 && at + k < line.steps.size() && pick == SIZE_MAX; ++k) {
						const Step& s = line.steps[at + k];
						if(s.player != me)
							continue;
						for(size_t o = 0; o < dec.options.size(); ++o)
							if(dec.options[o].label == s.label) {
								pick = o;
								at += k + 1;
								break;
							}
					}
					if(pick == SIZE_MAX) {
						if(dec.minor || dec.options.size() == 1) {
							pick = 0;
						} else {
							std::vector<double> w(dec.options.size());
							for(size_t i = 0; i < w.size(); ++i)
								w[i] = option_weight(d, dec, dec.options[i], me, cfg, static_cast<int>(f.steps.size()));
							double sum = 0;
							for(double x : w)
								sum += x;
							pick = sum > 0 ? std::discrete_distribution<size_t>(w.begin(), w.end())(rng) : 0;
						}
					}
					if(!dec.minor && !pass_kind(dec.options[pick].kind))
						last_play = dec.options[pick].label;
				} else {
					for(size_t o = 0; o < dec.options.size(); ++o)
						if(dec.options[o].kind == OptKind::Activate && db_.script_id(dec.options[o].code) == sid) {
							Point p;
							p.cand = c, p.sid = sid, p.root = rh, p.prefix = f, p.act = o, p.at = at, p.hit = last_play;
							p.answers = d.chain_depth() > 0 && d.chain_last_player() == me;
							found.push_back(std::move(p));
							break;
						}
					pick = (dec.minor || dec.options.size() == 1) ? 0 : pass_index(dec);
					if(pick == SIZE_MAX)
						pick = 0;
				}
				const Option& o = dec.options[pick];
				f.steps.push_back(make_step(dec, o));
				f.responses.push_back(o.response);
				if(!d.respond(o.response)) {
					broke = true;
					break;
				}
			}
			if(broke)
				continue;
			clean_on[{c, sid}] = score_end(d);
			// Answering one of `me`'s activations, where hand traps do their work (open windows only if
			// it never can): the first few, then spread over the rest.
			if(std::any_of(found.begin(), found.end(), [](const Point& p) { return p.answers; }))
				found.erase(std::remove_if(found.begin(), found.end(), [](const Point& p) { return !p.answers; }), found.end());
			if(found.size() > kPoints) {
				std::vector<Point> keep;
				for(size_t i = 0; i < kPoints; ++i) {
					const size_t idx = i < 2 ? i : 2 + (found.size() - 2) * (i - 1) / (kPoints - 1);
					keep.push_back(found[std::min(idx, found.size() - 1)]);
				}
				found = std::move(keep);
			}
			for(auto& p : found)
				points.push_back(std::move(p));
		}
	}
	// the earliest hits of every line first, so each line gets its most likely hits in the time
	std::vector<size_t> order(points.size());
	for(size_t i = 0; i < order.size(); ++i)
		order[i] = i;
	std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return points[a].prefix.steps.size() < points[b].prefix.steps.size(); });
	std::vector<double> value(points.size(), -1);
	std::vector<std::vector<std::vector<uint8_t>>> after(points.size());  // the history after the hit (worst branch)
	{
		std::atomic<size_t> next{0};
		auto work = [&](unsigned tid) {
			std::mt19937_64 rng(0x417ull * (tid + 3));
			Duel d(db_, scripts_);
			d.set_declare_pool(pool_);
			while(true) {
				const size_t oi = next.fetch_add(1);
				if(oi >= order.size() || stopped())
					break;
				const Point& p = points[order[oi]];
				const Trajectory& line = cands[p.cand].line;
				// to the hit: their activation, then their own choices up to `me`'s next one (the first
				// real one, a target, branched)
				auto h = roots[p.root].history;
				h.insert(h.end(), p.prefix.responses.begin(), p.prefix.responses.end());
				if(!d.replay(roots[p.root].setup, h))
					continue;
				const Decision dec0 = d.decision();
				if(p.act >= dec0.options.size())
					continue;
				h.push_back(dec0.options[p.act].response);
				if(!d.respond(h.back()))
					continue;
				std::vector<std::vector<std::vector<uint8_t>>> branches;  // their choices after it, per branch
				{
					std::vector<std::vector<uint8_t>> common;
					bool branched = false;
					for(int guard = 0; guard < 12 && !d.ended(); ++guard) {
						const Decision dec = d.decision();
						if(dec.options.empty() || dec.player == me)
							break;
						if(!branched && !dec.minor && dec.options.size() > 1 && pass_index(dec) == SIZE_MAX) {
							for(size_t o = 0; o < dec.options.size() && o < kBranches; ++o) {
								auto b = common;
								b.push_back(dec.options[o].response);
								branches.push_back(std::move(b));
							}
							branched = true;
							break;
						}
						size_t pick = (dec.minor || dec.options.size() == 1) ? 0 : pass_index(dec);
						if(pick == SIZE_MAX)
							pick = 0;
						common.push_back(dec.options[pick].response);
						if(!d.respond(common.back()))
							break;
					}
					if(!branched)
						branches.push_back(std::move(common));
				}
				double worst = 2;
				for(const auto& b : branches) {
					double best = -1;
					auto hb = h;
					hb.insert(hb.end(), b.begin(), b.end());
					for(int k = 0; k < kReplies && !stopped(); ++k) {
						if(!d.replay(roots[p.root].setup, hb))
							break;
						Trajectory g;
						if(!play_out(d, g, me, cfg, last_turn, &line.steps, p.at, false, true, rng))
							continue;
						best = std::max(best, score_end(d));
					}
					if(best >= 0 && best < worst) {
						worst = best;
						after[order[oi]] = std::move(hb);
					}
				}
				if(worst <= 1)
					value[order[oi]] = worst;
			}
		};
		run_workers(std::min<unsigned>(threads, static_cast<unsigned>(std::max<size_t>(1, order.size()))), work);
	}

	std::vector<std::vector<Step>> replies;  // per point: the search's best play after the hit
	// The worst hits of each hand trap on each line, played on with a short search of their own:
	// the few playouts above follow the line's later steps, and a line whose answer to the hit is a
	// different play (Regina after a stopped Lucina) needs a search to find it. Likeliest hand traps first.
	{
		std::vector<std::pair<double, size_t>> todo;  // (-chance, point)
		std::map<std::pair<size_t, uint32_t>, std::vector<size_t>> by;
		for(size_t i = 0; i < points.size(); ++i)
			if(value[i] >= 0)
				by[{points[i].cand, points[i].sid}].push_back(i);
		for(auto& [key, v] : by) {
			std::sort(v.begin(), v.end(), [&](size_t a, size_t b) { return value[a] < value[b]; });
			for(size_t k = 0; k < v.size() && k < 1; ++k)
				todo.push_back({-chance[key.second], v[k]});
		}
		std::stable_sort(todo.begin(), todo.end(), [](auto& a, auto& b) { return a.first < b.first; });
		replies.assign(points.size(), {});
		int refined = 0;
		for(size_t k = 0; k < todo.size() && !stopped(); ++k) {
			const size_t i = todo[k].second;
			const double left = seconds - elapsed();
			RootState r{roots[points[i].root].setup, roots[points[i].root].history};
			r.history.insert(r.history.end(), after[i].begin(), after[i].end());
			SearchConfig sc = cfg;
			sc.seconds = std::min(2.0, left / static_cast<double>(todo.size() - k));
			sc.iterations = std::max(40, cfg.iterations / 10);
			sc.horizon_turns = static_cast<int>(last_turn - root_turn) + 1;
			if(sc.seconds < 0.05)
				break;
			auto so = run({r}, me, sc);
			for(const auto& m : so.moves)
				for(const auto& t : m.best)
					if(t.reward > value[i]) {
						value[i] = t.reward;
						replies[i] = t.steps;
					}
			++refined;
		}
		if(dbg)
			std::fprintf(stderr, "openers: %d of %zu worst hits played on with a search\n", refined, todo.size());
	}

	// 5. The scores.
	// 5. Each line's clean end: followed on several samples with the opponent passing (as the hand traps
	// are checked), not the planned line's own end, where the opponent may have thrown cards away in
	// `me`'s turn (10 Dec: Angelechy's pass scored 0.89 from Unchained Ogre Shara destroying their own
	// card and a wasted Fuwalos in its End Phase; with them passing, 0.45-0.56).
	std::vector<double> clean_sum(cands.size(), 0.0);
	std::vector<int> clean_n(cands.size(), 0);
	const size_t clean_roots = std::min<size_t>(roots.size(), 6);
	for(size_t c = 0; c < cands.size() && !stopped(); ++c) {
		const Trajectory& line = cands[c].line;
		if(line.steps.size() <= cands[c].keep)
			continue;
		for(size_t r = 0; r < clean_roots; ++r) {
			Duel d(db_, scripts_);
			d.set_declare_pool(pool_);
			if(!d.replay(roots[r].setup, roots[r].history))
				continue;
			std::mt19937_64 rng(0xC1EA0ull + c * 31 + r);
			size_t at = 0;
			int steps = 0, mine = 0;
			bool broke = false;
			// Where the line stops fitting this sample (a draw brought other cards: Pot of Desires),
			// the rest of the turn is planned again from there (11 Dec, Filippo: with the playout prior
			// alone, Pot's lines scored low and hands holding Pot passed).
			std::vector<std::vector<uint8_t>> taken;
			size_t diverged_at = SIZE_MAX;
			Trajectory rest;
			while(!d.ended() && d.turn() <= last_turn && steps++ < cfg.max_rollout_steps) {
				const Decision dec = d.decision();
				if(dec.options.empty())
					break;
				size_t pick = SIZE_MAX;
				if(dec.player == me) {
					for(size_t k = 0; k < 6 && at + k < line.steps.size() && pick == SIZE_MAX; ++k) {
						const Step& st = line.steps[at + k];
						if(st.player != me)
							continue;
						for(size_t o = 0; o < dec.options.size(); ++o)
							if(dec.options[o].label == st.label) {
								pick = o;
								at += k + 1;
								break;
							}
					}
					if(pick == SIZE_MAX) {
						if(dec.minor || dec.options.size() == 1) {
							pick = 0;
						} else {
							if(diverged_at == SIZE_MAX)
								diverged_at = taken.size();
							std::vector<double> w(dec.options.size());
							for(size_t i = 0; i < w.size(); ++i)
								w[i] = option_weight(d, dec, dec.options[i], me, cfg, mine);
							double sum = 0;
							for(double x : w)
								sum += x;
							pick = sum > 0 ? std::discrete_distribution<size_t>(w.begin(), w.end())(rng) : 0;
						}
					}
					++mine;
				} else {
					pick = (dec.minor || dec.options.size() == 1) ? 0 : pass_index(dec);
					if(pick == SIZE_MAX)
						pick = 0;
				}
				if(diverged_at != SIZE_MAX) {
					rest.steps.push_back(make_step(dec, dec.options[pick]));
					rest.responses.push_back(dec.options[pick].response);
				}
				taken.push_back(dec.options[pick].response);
				if(!d.respond(dec.options[pick].response)) {
					broke = true;
					break;
				}
			}
			if(broke)
				continue;
			double end = score_end(d);
			if(diverged_at != SIZE_MAX && !rest.steps.empty() && !stopped()) {
				RootState from{roots[r].setup, roots[r].history};
				from.history.insert(from.history.end(), taken.begin(), taken.begin() + static_cast<long>(diverged_at));
				rest.root = 0;
				rest.reward = end;
				improve_line(from, rest, me, cfg, 0.8);
				end = std::max(end, rest.reward);
			}
			clean_sum[c] += end;
			++clean_n[c];
		}
	}
	for(size_t c = 0; c < cands.size(); ++c) {
		if(cands[c].line.steps.size() <= cands[c].keep)
			continue;
		OpenerCheck oc;
		oc.label = cands[c].label;
		oc.line = cands[c].line;
		oc.clean = clean_n[c] > 0 ? clean_sum[c] / clean_n[c] : oc.line.reward;
		oc.held = oc.clean;
		for(const auto& [sid, ch] : chance) {
			HandTrapHit hit;
			hit.code = sid;
			hit.chance = ch;
			auto cl = clean_on.find({c, sid});
			if(cl != clean_on.end())
				for(size_t i = 0; i < points.size(); ++i)
					if(points[i].cand == c && points[i].sid == sid && value[i] >= 0 && cl->second - value[i] > hit.damage) {
						hit.damage = cl->second - value[i];
						hit.where = points[i].hit;
						hit.at = points[i].at;
						hit.reply = i < replies.size() ? replies[i] : std::vector<Step>{};
					}
			oc.held -= ch * hit.damage;
			oc.hits.push_back(std::move(hit));
		}
		// The line keeps `me`'s moves and the other player's passes only: their plays in it were one
		// sample's, and a replay elsewhere can't meet them.
		{
			std::vector<size_t> kept_before(oc.line.steps.size() + 1, 0);
			std::vector<Step> mine;
			for(size_t i = 0; i < oc.line.steps.size(); ++i) {
				kept_before[i] = mine.size();
				const Step& st = oc.line.steps[i];
				if(st.player == me || is_pass_label(st.label))
					mine.push_back(st);
			}
			kept_before[oc.line.steps.size()] = mine.size();
			if(mine.size() != oc.line.steps.size()) {
				for(auto& h : oc.hits)
					h.at = kept_before[std::min(h.at, oc.line.steps.size())];
				oc.line.steps = std::move(mine);
				oc.line.responses.clear();
			}
		}
		result.push_back(std::move(oc));
	}
	std::stable_sort(result.begin(), result.end(), [](const OpenerCheck& a, const OpenerCheck& b) { return a.held > b.held; });
	if(dbg) {
		std::fprintf(stderr, "openers: %zu judged against %zu hand trap(s) (held in %d of %d sampled hands), %zu hits tried, %.1fs\n",
		             result.size(), chance.size(), with_any, samples, points.size(), elapsed());
		for(const auto& oc : result) {
			std::fprintf(stderr, "   %.3f held, %.3f clean: %s\n", oc.held, oc.clean, oc.label.substr(0, 80).c_str());
			if(std::getenv("YGOE_OPENER_LINES"))
				for(const auto& l : describe(oc.line, me, true))
					std::fprintf(stderr, "        | %s\n", l.substr(0, 150).c_str());
			for(const auto& h : oc.hits)
				if(h.damage > 0)
					std::fprintf(stderr, "      %s (%.0f%%) costs %.3f, on %s\n", db_.name(h.code).c_str(), 100 * h.chance, h.damage,
					             h.where.substr(0, 60).c_str());
		}
	}
	return result;
}

}  // namespace ygoe
