#include "teach.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <sstream>

#include "carddb.h"
#include "evaluate.h"
#include "json.h"
#include "live.h"
#include "ocgapi_constants.h"
#include "policy.h"
#include "search.h"

namespace ygoe {

namespace {

const char* phase_name(uint32_t phase) {
	switch(phase) {
		case PHASE_DRAW: return "draw";
		case PHASE_STANDBY: return "standby";
		case PHASE_MAIN1: return "main1";
		case PHASE_BATTLE_START:
		case PHASE_BATTLE_STEP:
		case PHASE_DAMAGE:
		case PHASE_DAMAGE_CAL:
		case PHASE_BATTLE: return "battle";
		case PHASE_MAIN2: return "main2";
		case PHASE_END: return "end";
		default: return "";
	}
}

bool judged(DecisionType t) {
	return t == DecisionType::Idle || t == DecisionType::Battle || t == DecisionType::Chain || t == DecisionType::EffectYesNo;
}

void list(std::ostringstream& o, const std::vector<std::string>& v) {
	o << "[";
	for(size_t i = 0; i < v.size(); ++i)
		o << (i ? "," : "") << json::quote(v[i]);
	o << "]";
}

std::string num(double v, int prec = 4) {
	char b[32];
	std::snprintf(b, sizeof b, "%.*f", prec, v);
	return b;
}

}  // namespace

TeachCandidate TeachRecorder::base(const LiveDuel& live, const Decision& d, const SearchOutput& so, const std::vector<std::string>& recent,
                                   double* best, double* second) const {
	TeachCandidate c;
	c.to = live.history().size();
	c.player = d.player;
	c.turn = static_cast<int>(live.duel().turn());
	c.phase = phase_name(live.duel().phase());
	c.type = decision_name(d.type);
	int total = 0;
	for(const auto& m : so.moves)
		total += m.visits;
	const int enough = std::max(3, total / 25);
	*best = -1, *second = -1;
	std::string pick;
	for(const auto& o : d.options) {
		c.labels.push_back(o.label);
		double mean = -1;
		int visits = 0;
		for(const auto& m : so.moves)
			if(m.label == o.label) {
				mean = m.mean, visits = m.visits;
				break;
			}
		c.means.push_back(mean);
		c.visits.push_back(visits);
		if(visits >= enough) {
			if(mean > *best) {
				*second = *best;
				*best = mean;
				pick = o.label;
			} else if(mean > *second)
				*second = mean;
		}
	}
	c.pick = pick.empty() && !so.moves.empty() ? so.moves.front().label : pick;
	const size_t from = recent.size() > 6 ? recent.size() - 6 : 0;
	c.recent.assign(recent.begin() + static_cast<std::ptrdiff_t>(from), recent.end());
	return c;
}

void TeachRecorder::on_search(const LiveDuel& live, const Decision& d, const SearchOutput& so, const std::vector<std::string>& recent) {
	if(d.minor || d.options.size() < 2 || !judged(d.type) || live.duel().ended())
		return;
	Rec r;
	double second = -1;
	r.c = base(live, d, so, recent, &r.best, &second);
	if(r.best < 0)
		return;
	r.close = second >= 0 && r.best - second < 0.03;
	if(r.close)
		r.c.gap = r.best - second;
	const auto& duel = live.duel();
	if(duel.turn() == 2 && d.type == DecisionType::Idle && duel.phase() == PHASE_MAIN1 && d.player == duel.turn_player() &&
	   !second_seen_[d.player]) {
		second_seen_[d.player] = true;
		r.second = true;
	}
	for(const auto& o : d.options)
		if(o.code && o.loc == LOCATION_HAND &&
		   (o.kind == OptKind::Activate || o.kind == OptKind::Summon || o.kind == OptKind::MSet) &&
		   live.evaluator().usable_hand_trap(duel.player_hints(d.player), d.player, o.code, LOCATION_HAND)) {
			r.handtrap = true;
			break;
		}
	records_.push_back(std::move(r));
}

void TeachRecorder::on_human(const LiveDuel& live, const Decision& d, const SearchOutput& so, const std::string& chosen, double gap,
                             const std::vector<std::string>& recent, size_t to) {
	if(gap < 0.1 || d.options.size() < 2)
		return;
	Rec r;
	double second = -1;
	r.c = base(live, d, so, recent, &r.best, &second);
	r.c.human = chosen;
	r.c.to = to;
	r.c.gap = gap;
	r.human = true;
	records_.push_back(std::move(r));
}

std::vector<TeachCandidate> TeachRecorder::finish(size_t max) {
	std::vector<TeachCandidate> all;
	for(size_t i = 0; i < records_.size(); ++i) {
		Rec& r = records_[i];
		// regret: the decider's rating 2 turns on, at its lowest, 0.25 or more under this one
		double low = r.best;
		for(size_t k = i + 1; k < records_.size(); ++k) {
			const Rec& n = records_[k];
			if(n.c.turn > r.c.turn + 2)
				break;
			if(n.c.player == r.c.player && !n.human)
				low = std::min(low, n.best);
		}
		auto add = [&](const char* src, double priority, double gap) {
			TeachCandidate c = r.c;
			c.src = src;
			c.priority = priority;
			c.gap = gap;
			all.push_back(std::move(c));
		};
		if(r.human)
			add("human", 1.0 + r.c.gap, r.c.gap);
		if(!r.human && r.best - low >= 0.25)
			add("regret", 1.0 + (r.best - low), r.best - low);
		if(r.second)
			add("second", 1.0, 0);
		if(r.handtrap)
			add("handtrap", 0.6 + (r.close ? 0.3 : 0), r.close ? r.c.gap : 0);
		if(r.close)
			add("close", 0.5 + (0.03 - r.c.gap) * 10, r.c.gap);
	}
	// the best of each kind first, then by priority; one per turn and per position
	std::stable_sort(all.begin(), all.end(), [](const TeachCandidate& a, const TeachCandidate& b) { return a.priority > b.priority; });
	std::vector<TeachCandidate> out;
	std::set<std::string> kinds;
	std::set<int> turns;
	std::set<size_t> at;
	for(int pass = 0; pass < 2 && out.size() < max; ++pass)
		for(const auto& c : all) {
			if(out.size() >= max)
				break;
			if(turns.count(c.turn) || at.count(c.to) || (pass == 0 && kinds.count(c.src)))
				continue;
			kinds.insert(c.src);
			turns.insert(c.turn);
			at.insert(c.to);
			out.push_back(c);
		}
	records_.clear();
	return out;
}

std::string teach_game_line(const std::string& game, const std::string& replay, const std::string deck[2], const int arch[2],
                            const std::vector<TeachCandidate>& cands) {
	std::ostringstream o;
	o.imbue(std::locale::classic());
	o << "{\"kind\":\"qgame\",\"g\":" << json::quote(game) << ",\"decks\":[" << json::quote(deck[0]) << "," << json::quote(deck[1])
	  << "],\"arch\":[" << arch[0] << "," << arch[1] << "],\"replay\":" << replay << ",\"cands\":[";
	for(size_t i = 0; i < cands.size(); ++i) {
		const auto& c = cands[i];
		o << (i ? "," : "") << "{\"src\":" << json::quote(c.src) << ",\"to\":" << c.to << ",\"p\":" << c.player << ",\"turn\":" << c.turn
		  << ",\"phase\":" << json::quote(c.phase) << ",\"type\":" << json::quote(c.type) << ",\"labels\":";
		list(o, c.labels);
		o << ",\"means\":[";
		for(size_t k = 0; k < c.means.size(); ++k)
			o << (k ? "," : "") << num(c.means[k]);
		o << "],\"visits\":[";
		for(size_t k = 0; k < c.visits.size(); ++k)
			o << (k ? "," : "") << c.visits[k];
		o << "],\"pick\":" << json::quote(c.pick);
		if(!c.human.empty())
			o << ",\"human\":" << json::quote(c.human);
		o << ",\"gap\":" << num(c.gap) << ",\"priority\":" << num(c.priority) << ",\"recent\":";
		list(o, c.recent);
		o << "}";
	}
	o << "]}";
	return o.str();
}

bool teach_held_out(const std::string& id) {
	uint32_t h = 2166136261u;
	for(unsigned char ch : id)
		h = (h ^ ch) * 16777619u;
	return h % 5 == 0;
}

namespace {

struct Answer {
	std::string id, label;
	std::vector<std::string> also;
	bool skip = false;
};

// The latest answer of each item (answers in the order given; later lines win).
std::map<std::string, Answer> latest(const std::vector<json::Value>& answers) {
	std::map<std::string, std::pair<double, Answer>> by;
	size_t order = 0;
	for(const auto& v : answers) {
		if(!v.is_object() || v["id"].type() != json::Value::String)
			continue;
		Answer a;
		a.id = v["id"].str();
		a.label = v["label"].str();
		a.skip = v["skip"].boolean(false) || a.label.empty();
		for(const auto& x : v["also"].items())
			a.also.push_back(x.str());
		const double t = v["t"].num(0) * 1e6 + static_cast<double>(order++);
		auto it = by.find(a.id);
		if(it == by.end() || it->second.first <= t)
			by[a.id] = {t, a};
	}
	std::map<std::string, Answer> out;
	for(auto& [id, p] : by)
		out[id] = p.second;
	return out;
}

struct Item {
	const json::Value* item = nullptr;
	const json::Value* replay = nullptr;
};

std::map<std::string, Item> items_of(const json::Value& queue) {
	std::map<std::string, Item> out;
	for(const auto& it : queue["items"].items()) {
		const std::string g = it["g"].str();
		const json::Value& r = queue["games"][g];
		if(!r.is_object())
			continue;
		out[it["id"].str()] = {&it, &r};
	}
	return out;
}

// The position of an item rebuilt; null if it doesn't rebuild to the same decision.
std::unique_ptr<LiveDuel> rebuild(const CardDB& db, ScriptCache& scripts, const Item& it, DuelSetup* setup_out, std::string* err) {
	DuelSetup setup;
	std::vector<ReplayStep> steps;
	if(!setup_from_json((*it.replay)["setup"], setup, err) || !replay_steps_from_json((*it.replay)["responses"], steps, err))
		return nullptr;
	const size_t to = static_cast<size_t>((*it.item)["to"].integer(0));
	if(to > steps.size()) {
		*err = "past the replay's end";
		return nullptr;
	}
	auto live = std::make_unique<LiveDuel>(db, scripts, setup, steps, to);
	if(!live->ok()) {
		*err = live->error();
		return nullptr;
	}
	const Decision& d = live->duel().decision();
	std::set<std::string> have, want;
	for(const auto& o : d.options)
		have.insert(o.label);
	for(const auto& l : (*it.item)["labels"].items())
		want.insert(l.str());
	if(have != want) {
		*err = "the answers differ from the queue's";
		return nullptr;
	}
	if(setup_out)
		*setup_out = setup;
	return live;
}

Deck deck_of(const DuelSetup& s, int p) {
	Deck d;
	d.main = s.players[p].main;
	d.main.insert(d.main.end(), s.players[p].hand.begin(), s.players[p].hand.end());
	d.extra = s.players[p].extra;
	return d;
}

}  // namespace

TeachAnswerStats teach_answers(const CardDB& db, ScriptCache& scripts, const json::Value& queue, const std::vector<json::Value>& answers,
                               std::ostream* examples, std::ostream* positions, int value_iterations) {
	TeachAnswerStats st;
	const auto items = items_of(queue);
	const Policy features(db);
	for(const auto& [id, a] : latest(answers)) {
		++st.answers;
		auto it = items.find(id);
		if(a.skip || it == items.end()) {
			++st.skipped;
			continue;
		}
		std::string err;
		DuelSetup setup;
		auto live = rebuild(db, scripts, it->second, &setup, &err);
		if(!live) {
			++st.skipped;
			st.errors.push_back(id + ": " + err);
			continue;
		}
		const Decision d = live->duel().decision();
		size_t chosen = d.options.size();
		for(size_t k = 0; k < d.options.size(); ++k)
			if(d.options[k].label == a.label)
				chosen = k;
		if(chosen == d.options.size()) {
			++st.skipped;
			st.errors.push_back(id + ": no answer \"" + a.label + "\"");
			continue;
		}
		if(examples && !teach_held_out(id)) {
			const PolicyContext c{live->duel().turn_player(), live->steps_this_turn(), live->duel().chain_depth()};
			std::ostringstream o;
			o.imbue(std::locale::classic());
			o << "{\"kind\":\"hex\",\"src\":\"teach\",\"game\":" << json::quote("teach-" + id) << ",\"g\":" << json::quote("teach-" + id) << ",\"o\":[";
			for(size_t i = 0; i < d.options.size(); ++i) {
				std::vector<uint32_t> f;
				features.features(d, d.options[i], c, f);
				o << (i ? "," : "") << "[";
				for(size_t k = 0; k < f.size(); ++k)
					o << (k ? "," : "") << f[k];
				o << "]";
			}
			o << "],\"p\":[";
			for(size_t i = 0; i < d.options.size(); ++i)
				o << (i ? "," : "") << playout_weight(d, d.options[i], c.turn_player, c.steps_this_turn);
			// the answer, and the ones marked "also fine" sharing the target
			std::vector<double> t(d.options.size(), 0.0);
			t[chosen] = 1;
			for(const auto& l : a.also)
				for(size_t i = 0; i < d.options.size(); ++i)
					if(d.options[i].label == l && i != chosen)
						t[i] = 1;
			double sum = 0;
			for(double x : t)
				sum += x;
			o << "],\"t\":[";
			for(size_t i = 0; i < t.size(); ++i)
				o << (i ? "," : "") << num(t[i] / sum, 4);
			o << "],\"w\":" << num(kTeachWeight, 1) << ",\"gap\":0}\n";
			*examples << o.str();
			++st.examples;
		}
		if(positions && value_iterations > 0) {
			// the deciding player's rating of the answer, from a deeper search
			live->set_threads(1);
			const SearchOutput so = live->value_moves(value_iterations, 60, 4);
			double z = -1;
			for(const auto& m : so.moves)
				if(m.label == a.label && m.visits > 0)
					z = m.mean;
			const uint8_t me = d.player;
			if(z >= 0 && live->respond(chosen) && !live->duel().ended()) {
				const Board b = live->duel().board();
				Evaluator base(db, deck_of(setup, 0), deck_of(setup, 1));
				base.set_value_net(nullptr);
				const uint8_t next = static_cast<uint8_t>(1 - b.turn_player);
				const auto ev = base.evaluate(b, me, next);
				const auto f = base.features(b, me, next, ev.value);
				const auto cids = base.card_ids(b, me);
				std::ostringstream o;
				o.imbue(std::locale::classic());
				o << "{\"z\":" << num(z) << ",\"fin\":1,\"raw\":" << ev.raw << ",\"turn\":" << b.turn << ",\"me\":" << int(me)
				  << ",\"i\":0,\"game\":" << json::quote("teach-" + id) << ",\"src\":\"teach\",\"f\":[";
				for(size_t i = 0; i < f.size(); ++i)
					o << (i ? "," : "") << f[i];
				o << "],\"c\":[";
				for(size_t i = 0; i < cids.size(); ++i)
					o << (i ? "," : "") << cids[i];
				o << "]}\n";
				*positions << o.str();
				++st.positions;
			}
		}
	}
	return st;
}

TeachCheck teach_check(const CardDB& db, ScriptCache& scripts, const json::Value& queue, const std::vector<json::Value>& answers,
                       std::shared_ptr<const ValueNet> net, std::shared_ptr<const Policy> policy, int iterations, int max,
                       bool only_held_out) {
	TeachCheck tc;
	const auto items = items_of(queue);
	// newest answers first
	std::vector<std::pair<double, Answer>> order;
	{
		std::map<std::string, double> when;
		for(const auto& v : answers)
			if(v.is_object() && v["id"].type() == json::Value::String)
				when[v["id"].str()] = std::max(when[v["id"].str()], v["t"].num(0));
		for(const auto& [id, a] : latest(answers))
			if(!a.skip && items.count(id))
				order.push_back({when[id], a});
		std::stable_sort(order.begin(), order.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
	}
	for(const auto& [t, a] : order) {
		if(tc.checked >= max)
			break;
		const bool held = teach_held_out(a.id);
		if(only_held_out && !held)
			continue;
		std::string err;
		auto live = rebuild(db, scripts, items.at(a.id), nullptr, &err);
		if(!live)
			continue;
		live->set_threads(1);
		live->set_iterations(iterations);
		for(int p = 0; p < 2; ++p) {
			live->set_value_net(p, net);
			live->set_policy(p, policy);
		}
		const std::string pick = live->bot_move(BotLevel::Normal);
		const bool ok = pick == a.label || std::find(a.also.begin(), a.also.end(), pick) != a.also.end();
		++tc.checked;
		tc.matched += ok;
		if(held) {
			++tc.held_out;
			tc.held_out_matched += ok;
		}
		if(!ok)
			tc.missed.push_back(a.id);
	}
	return tc;
}

}  // namespace ygoe
