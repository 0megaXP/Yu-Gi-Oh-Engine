#include "learn.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <set>
#include <thread>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <map>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>

#include "carddb.h"
#include "duel.h"
#include "eval_params.h"
#include "book.h"
#include "evaluate.h"
#include "json.h"
#include "live.h"
#include "nettrain.h"
#include "nonengine.h"
#include "pieces.h"
#include "policy.h"
#include "reference.h"
#include "search.h"
#include "selfplay.h"
#include "valuenet.h"
#include "workers.h"

namespace ygoe {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

std::string read_text(const fs::path& p) {
	std::ifstream f(p, std::ios::binary);
	if(!f)
		return "";
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

// Written whole or not at all (a stopped session leaves the old file).
void write_text(const fs::path& p, const std::string& text) {
	fs::path tmp = p;
	tmp += ".tmp";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		f << text;
	}
	std::error_code ec;
	fs::rename(tmp, p, ec);
	if(ec) {
		fs::remove(p, ec);
		fs::rename(tmp, p, ec);
	}
}

// `lines` added at the end of the file, which keeps its last `keep` lines.
void append_keep(const fs::path& p, const std::vector<std::string>& lines, size_t keep) {
	std::deque<std::string> all;
	{
		std::ifstream in(p);
		std::string l;
		while(std::getline(in, l))
			if(!l.empty())
				all.push_back(std::move(l));
	}
	for(const auto& l : lines)
		all.push_back(l);
	while(all.size() > keep)
		all.pop_front();
	std::string out;
	for(const auto& l : all)
		out += l + "\n";
	write_text(p, out);
}

std::vector<std::string> read_lines(const fs::path& p) {
	std::vector<std::string> out;
	std::ifstream in(p);
	std::string l;
	while(std::getline(in, l))
		if(!l.empty())
			out.push_back(std::move(l));
	return out;
}

std::shared_ptr<const ValueNet> net_of(const std::string& text) {
	if(text.empty())
		return nullptr;
	auto n = std::make_shared<ValueNet>();
	if(!n->parse(text))
		return nullptr;
	return n;
}

// A bot's policy from a learned one (JSON), as every search uses the self-play policy.
std::shared_ptr<const Policy> bot_policy(const CardDB& db, const std::string& text) {
	if(text.empty())
		return nullptr;
	Policy q(db);
	if(!q.from_json(text) || !q.trained())
		return nullptr;
	auto p = std::make_shared<Policy>(db);
	p->add(q, Policy::kSelfPlayScale);
	return p;
}

bool parse_example(const std::string& line, PolicyExample& e, std::string& game) {
	auto v = json::Value::parse(line);
	if(!v.is_object())
		return false;
	e = PolicyExample{};
	for(const auto& o : v["o"].items()) {
		std::vector<uint32_t> f;
		for(const auto& x : o.items())
			f.push_back(static_cast<uint32_t>(x.integer()) % Policy::kDim);
		e.options.push_back(std::move(f));
	}
	for(const auto& x : v["p"].items())
		e.prior.push_back(static_cast<float>(x.num(1)));
	for(const auto& x : v["t"].items())
		e.target.push_back(static_cast<float>(x.num(0)));
	if(e.options.size() < 2 || e.prior.size() != e.options.size() || e.target.size() != e.options.size())
		return false;
	e.chosen = static_cast<int>(std::max_element(e.target.begin(), e.target.end()) - e.target.begin());
	e.weight = static_cast<float>(v["w"].num(1));
	game = v["g"].str();
	return true;
}

std::string num(double v) {
	char b[32];
	std::snprintf(b, sizeof b, "%.4f", v);
	return b;
}

// Pieces of `lib` the deck can play: every starting-hand card is in it.
std::vector<LibraryPiece> playable_by(const CardDB& db, const Deck& deck, const std::vector<LibraryPiece>& lib) {
	std::vector<uint32_t> cards;
	for(auto c : deck.main)
		cards.push_back(db.script_id(c));
	for(auto c : deck.extra)
		cards.push_back(db.script_id(c));
	std::sort(cards.begin(), cards.end());
	std::vector<LibraryPiece> out;
	for(const auto& p : lib) {
		bool ok = !p.piece.needs_hand.empty();
		for(auto c : p.piece.needs_hand)
			ok = ok && std::binary_search(cards.begin(), cards.end(), db.script_id(c));
		if(ok)
			out.push_back(p);
	}
	return out;
}

// Plays games and writes each one to disk the moment it ends (so a session cut off by a closed
// app or a sleeping computer loses only the game being played): the Main Phase positions from
// both sides (self-play's format, tools/ml/train.py and nettrain.h read them) and the searches
// of the players in `example_sides` (bit per player) as move-policy examples.
class Recorder {
public:
	Recorder(const CardDB& db, ScriptCache& scripts, fs::path positions, fs::path examples)
	    : db_(db), scripts_(scripts), features_(db), pos_path_(std::move(positions)), ex_path_(std::move(examples)) {}

	// Also each game's non-engine cards (self-play's --games-out: which each side had in hand
	// early, for the non-engine values, tools/ml/nonengine.py) to `games`, and, with `explore` > 0,
	// the chances to use one (--ne-out, for their timing: a share of them turned around, as the
	// nightly runs do with --ne-explore) to `ne`.
	void card_records(fs::path games, fs::path ne, double explore) {
		games_path_ = std::move(games);
		ne_path_ = std::move(ne);
		ne_explore_ = explore;
	}

	Game play(const Deck& d0, const Deck& d1, const Bot& b0, const Bot& b1, uint64_t seed, const PlayConfig& pc_in,
	          const std::string& gid, int example_sides) {
		PlayConfig pc = pc_in;
		// the non-engine cards each player had in hand early (turns 1-4), and the chances to use one
		std::set<uint32_t> seen[2];
		struct NeChance {
			uint8_t player;
			std::vector<float> f;
			bool used;
		};
		std::vector<NeChance> chances;
		if(!ne_path_.empty() && ne_explore_ > 0) {
			pc.ne_explore = ne_explore_;
			pc.ne_hook = [&](uint8_t player, const std::vector<float>& f, bool used) { chances.push_back({player, f, used}); };
		}
		Evaluator base(db_, d0, d1);
		base.set_value_net(nullptr);  // the network learns a correction to the plain evaluator
		struct P {
			std::vector<float> f;
			double raw;
			uint8_t me;
			std::vector<uint32_t> c;
		};
		std::vector<P> pos;
		std::vector<std::string> ex;
		uint32_t last_turn = 0;
		int this_turn = 0;
		LiveDuel* current = nullptr;
		auto record = [&](LiveDuel& live) {
			Board b = live.duel().board();
			if(!games_path_.empty() && !pc.start && b.turn <= 4)
				for(uint8_t p = 0; p < 2; ++p)
					for(const auto& c : b.hand[p])
						if(c.code)
							seen[p].insert(c.code);
			if(b.turn != last_turn) {
				last_turn = b.turn;
				this_turn = 0;
			}
			if(++this_turn > 6)
				return;  // a few per turn is enough (they are much alike)
			const uint8_t next = static_cast<uint8_t>(1 - b.turn_player);
			for(uint8_t me = 0; me < 2; ++me) {
				auto ev = base.evaluate(b, me, next);
				pos.push_back({base.features(b, me, next, ev.value), ev.raw, me, base.card_ids(b, me)});
			}
		};
		LiveDuel::SearchHook hook = [&](const Decision& d, const SearchOutput& so) {
			if(!(example_sides & (1 << d.player)) || d.minor || d.options.size() < 2 || ex.size() >= 40 || !current)
				return;
			int total = 0;
			for(const auto& m : so.moves)
				total += m.visits;
			if(total < 40 || so.moves.front().visits > total * 0.97)
				return;  // too few, or the search had no doubt: little to learn
			std::vector<float> target(d.options.size(), 0.0f);
			for(const auto& m : so.moves)
				for(size_t i = 0; i < d.options.size(); ++i)
					if(d.options[i].label == m.label) {
						target[i] += static_cast<float>(m.visits) / static_cast<float>(total);
						break;
					}
			const PolicyContext c{current->duel().turn_player(), current->steps_this_turn(), current->duel().chain_depth()};
			std::ostringstream o;
			o.imbue(std::locale::classic());
			o << "{\"g\":" << json::quote(gid) << ",\"o\":[";
			for(size_t i = 0; i < d.options.size(); ++i) {
				std::vector<uint32_t> f;
				features_.features(d, d.options[i], c, f);
				o << (i ? "," : "") << "[";
				for(size_t k = 0; k < f.size(); ++k)
					o << (k ? "," : "") << f[k];
				o << "]";
			}
			o << "],\"p\":[";
			for(size_t i = 0; i < d.options.size(); ++i)
				o << (i ? "," : "") << playout_weight(d, d.options[i], c.turn_player, c.steps_this_turn);
			o << "],\"t\":[";
			for(size_t i = 0; i < target.size(); ++i)
				o << (i ? "," : "") << target[i];
			o << "]}";
			ex.push_back(o.str());
		};
		Game g = play_game(db_, scripts_, d0, d1, seed, pc, b0, b1, record, hook, &current);
		if(g.stopped)
			return g;  // cut short by Stop: its result would teach the wrong thing
		std::lock_guard<std::mutex> lk(mu_);  // (several games may end at once)
		{
			std::ofstream out(pos_path_, std::ios::app | std::ios::binary);
			out.imbue(std::locale::classic());
			int idx[2] = {0, 0};
			for(const auto& p : pos) {
				out << "{\"z\":" << (p.me == 0 ? g.z0 : 1.0 - g.z0) << ",\"fin\":" << (g.finished ? 1 : 0) << ",\"raw\":" << p.raw
				    << ",\"me\":" << int(p.me) << ",\"i\":" << idx[p.me]++ << ",\"game\":" << json::quote(gid) << ",\"f\":[";
				for(size_t i = 0; i < p.f.size(); ++i)
					out << (i ? "," : "") << p.f[i];
				out << "],\"c\":[";
				for(size_t i = 0; i < p.c.size(); ++i)
					out << (i ? "," : "") << p.c[i];
				out << "]}\n";
			}
		}
		if(!ex.empty()) {
			std::ofstream out(ex_path_, std::ios::app | std::ios::binary);
			for(const auto& l : ex)
				out << l << "\n";
		}
		if(!ne_path_.empty() && !chances.empty()) {
			std::ofstream out(ne_path_, std::ios::app | std::ios::binary);
			out.imbue(std::locale::classic());
			for(const auto& c : chances) {
				out << "{\"g\":" << json::quote(gid) << ",\"z\":" << (c.player == 0 ? g.z0 : 1.0 - g.z0) << ",\"u\":" << (c.used ? 1 : 0)
				    << ",\"f\":[";
				for(size_t i = 0; i < c.f.size(); ++i)
					out << (i ? "," : "") << c.f[i];
				out << "]}\n";
			}
		}
		if(!games_path_.empty() && !pc.start) {
			std::ofstream out(games_path_, std::ios::app | std::ios::binary);
			out.imbue(std::locale::classic());
			out << "{\"g\":" << json::quote(gid) << ",\"z0\":" << g.z0 << ",\"fin\":" << (g.finished ? 1 : 0) << ",\"arch\":["
			    << archetype_key(db_, d0) << "," << archetype_key(db_, d1) << "],\"ne\":[";
			for(int p = 0; p < 2; ++p) {
				out << (p ? "," : "") << "[";
				bool first = true;
				for(const auto& c : nonengine(p ? d1 : d0)) {
					if(c.engine() || !c.copies)
						continue;
					const uint32_t sid = db_.script_id(c.code);
					out << (first ? "" : ",") << "{\"c\":" << sid << ",\"n\":" << c.copies << ",\"seen\":" << (seen[p].count(sid) ? 1 : 0)
					    << "}";
					first = false;
				}
				out << "]";
			}
			out << "]}\n";
		}
		positions += static_cast<int>(pos.size());
		examples += static_cast<int>(ex.size());
		return g;
	}

	int positions = 0, examples = 0;  // written by this recorder

private:
	// a deck's non-engine cards (classified once; called under mu_)
	const std::vector<NeCard>& nonengine(const Deck& d) {
		auto it = ne_of_.find(&d);
		if(it == ne_of_.end())
			it = ne_of_.emplace(&d, classify_nonengine(db_, d)).first;
		return it->second;
	}

	std::mutex mu_;
	const CardDB& db_;
	ScriptCache& scripts_;
	Policy features_;
	fs::path pos_path_, ex_path_, games_path_, ne_path_;
	double ne_explore_ = 0;
	std::map<const Deck*, std::vector<NeCard>> ne_of_;
};

// A format deck's opening book (book.h), from the folder of books the app keeps (<deck name>.json);
// null when there is none.
std::shared_ptr<const OpeningBook> book_for(const CardDB& db, const std::string& dir, const std::string& name) {
	if(dir.empty() || name.empty())
		return nullptr;
	const std::string text = read_text(fs::path(dir) / (name + ".json"));
	if(text.empty())
		return nullptr;
	auto b = std::make_shared<OpeningBook>();
	if(!b->parse(db, text) || !b->size())
		return nullptr;
	return b;
}

// A best-of-3 match: game 1 by a coin flip, then the loser chooses to go first or second, games
// 2 and 3 with both decks sided for the matchup. `on_game` after each game (false: stop).
// A training game cut for time (PlayConfig::max_seconds): its last moves, kept in the folder
// (slow_games.jsonl, the latest 20) to see what the bots kept doing.
// A game with a move cancelled for taking too long (PlayConfig::move_limit) too, and one stuck
// (a move that didn't return after being cancelled: written from the watchdog). "replay": the
// game as a replay; the app sends these lines with the training's uploads (local-slow-*).
std::mutex slow_mu;
void note_slow_game(const fs::path& dir, const std::string& gid, const Game& g, bool stuck = false) {
	// (a game cut at the turn limit carries its last moves too: it isn't one of these)
	if(!stuck && !g.timed_out && !g.slow_move && g.why != "moves")
		return;
	std::ostringstream o;
	o << "{\"game\":" << json::quote(gid) << ",\"at\":" << std::time(nullptr) << ",\"timed_out\":" << (g.timed_out ? "true" : "false")
	  << ",\"slow_move\":" << (g.slow_move ? "true" : "false") << ",\"stuck\":" << (stuck ? "true" : "false")
	  << ",\"turns\":" << g.turns << ",\"moves\":" << g.moves << ",\"last_moves\":[";
	for(size_t i = 0; i < g.last_moves.size(); ++i)
		o << (i ? "," : "") << json::quote(g.last_moves[i]);
	o << "]";
	if(!g.replay.empty())
		o << ",\"replay\":" << g.replay;
	o << "}";
	std::lock_guard<std::mutex> lk(slow_mu);
	append_keep(dir / "slow_games.jsonl", {o.str()}, 20);
}

// Training plays several games at once, each searching with a share of the cores: the bots'
// searches are short (200-800 iterations) and gain little from many threads, so more games side by
// side make more games per hour. One core stays free (training_threads()). YGOE_TRAIN_WORKERS sets
// the number of games (tests, measuring).
unsigned train_workers() {
	if(const char* e = std::getenv("YGOE_TRAIN_WORKERS"))
		return static_cast<unsigned>(std::clamp(std::atoi(e), 1, 16));
	const int usable = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 16);
	return static_cast<unsigned>(std::clamp(usable / 2, 1, 6));
}
int threads_per_game(unsigned workers) {
	const int usable = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 16);
	return std::max(1, usable / static_cast<int>(workers));
}

// A move longer than this is cancelled in training (the bot plays what it has by then).
double move_limit() {
	const char* e = std::getenv("YGOE_MOVE_SECONDS");  // (tests)
	return e ? std::atof(e) : 60.0;
}

// Training's play settings shared by its sessions: a time limit per game, the search threads.
double game_seconds() {
	const char* e = std::getenv("YGOE_GAME_SECONDS");  // (tests)
	return e ? std::atof(e) : 600.0;
}

template <class F>
void play_match(const CardDB& db, Siding& siding, const std::vector<Deck>& decks, size_t a, size_t b, std::mt19937_64& rng,
                F&& play_one) {
	int wins[2] = {0, 0};
	bool a_first = rng() % 2 == 0;
	for(int game = 1; game <= 3 && wins[0] < 2 && wins[1] < 2; ++game) {
		const Deck& da = game == 1 ? decks[a] : siding.sided(a, b, a_first, decks);
		const Deck& dbk = game == 1 ? decks[b] : siding.sided(b, a, !a_first, decks);
		double za = 0.5;  // a's result
		if(!play_one(da, dbk, a_first, game, za))
			return;
		const bool a_won = za > 0.5;
		if(za != 0.5)
			++wins[a_won ? 0 : 1];
		const bool a_lost = !a_won;
		const bool loser_first = choose_first(db, a_lost ? decks[a] : decks[b], a_lost ? decks[b] : decks[a]);
		a_first = a_lost ? loser_first : !loser_first;
	}
}

}  // namespace

std::string learn_status(const std::string& dir) {
	std::string s = read_text(fs::path(dir) / "learn.json");
	return s.empty() ? "{}" : s;
}

std::string learn_deck(const CardDB& db, ScriptCache& scripts, const LearnConfig& cfg) {
	const fs::path dir(cfg.dir);
	std::error_code ec;
	fs::create_directories(dir, ec);
	if(cfg.opponents.empty())
		return "{\"error\":\"no opponents to play against\"}";
	auto stopped = [&] { return cfg.cancel && cfg.cancel->load(); };
	const auto t0 = Clock::now();
	const double session = std::max(1.0, cfg.minutes) * 60.0;
	auto elapsed = [&] { return std::chrono::duration<double>(Clock::now() - t0).count(); };
	std::string* phase_now = nullptr;  // (pc.tick's copy of the last report, set below)
	std::mutex phase_mu;               // (pc.tick reads it from the game's watchdog thread)
	auto report = [&](const std::string& phase) {
		if(phase_now) {
			std::lock_guard<std::mutex> lk(phase_mu);
			*phase_now = phase;
		}
		if(cfg.progress)
			cfg.progress(phase, static_cast<int>(std::min(elapsed(), session)), static_cast<int>(session));
	};

	// the deck's current network and policy: its own, or the format's to start from
	const fs::path net_path = dir / "value_net.json", pol_path = dir / "policy.json";
	const fs::path pos_path = dir / "positions.jsonl", ex_path = dir / "policy_examples.jsonl";
	std::string net_json = read_text(net_path), pol_json = read_text(pol_path);
	if(net_json.empty())
		net_json = cfg.base_net;
	if(pol_json.empty())
		pol_json = cfg.base_policy;

	std::shared_ptr<const PieceGuide> guide;
	if(!cfg.library.empty())
		guide = std::make_shared<PieceGuide>(cfg.library, &db);
	// the opponents' bots: the format's, each with its deck's opening book when the app has it
	const auto opp_policy = bot_policy(db, cfg.base_policy);
	std::vector<Bot> opp_bots(1 + cfg.opponents.size());
	for(size_t i = 0; i < cfg.opponents.size(); ++i) {
		opp_bots[1 + i] = Bot{db.value_net(), opp_policy, nullptr, db.nonengine_timing()};
		opp_bots[1 + i].book = book_for(db, cfg.books, cfg.opponents[i].name);
	}
	const auto deck_book = book_for(db, cfg.books, cfg.name);
	std::vector<Deck> decks{cfg.deck};
	for(const auto& o : cfg.opponents)
		decks.push_back(o.deck);
	Siding siding(db);
	std::mt19937_64 rng(cfg.seed ^ static_cast<uint64_t>(std::time(nullptr)));

	PlayConfig pc;
	pc.iterations = cfg.iterations;
	pc.max_turns = cfg.turns;
	pc.explore = 0.25;
	pc.explore_moves = 2;
	pc.stop = cfg.cancel;
	pc.max_seconds = game_seconds();
	const unsigned workers = train_workers();
	pc.threads = threads_per_game(workers);
	// the time shown keeps moving during a long game (the last report again, every 5 seconds)
	std::string last_phase = "Starting";
	phase_now = &last_phase;
	auto last_tick = Clock::now();
	pc.move_limit = move_limit();
	pc.tick = [&](double move_s, bool stuck) {
		std::string phase;
		{
			// (every game's watchdog calls this: one report a second for them all)
			std::lock_guard<std::mutex> lk(phase_mu);
			if(std::chrono::duration<double>(Clock::now() - last_tick).count() < 1)
				return;
			last_tick = Clock::now();
			phase = last_phase;
		}
		if(stuck)
			phase = "A training game got stuck: close the app and start the session again (its finished games are saved)";
		else if(move_s > 20)
			phase += " (a move has been running for " + std::to_string(static_cast<int>(move_s)) + " s)";
		if(cfg.progress)
			cfg.progress(phase, static_cast<int>(std::min(elapsed(), session)), static_cast<int>(session));
	};
	pc.on_stuck = [&](const std::string& replay) {
		Game g;
		g.replay = replay;
		g.last_moves = {"stuck: a move didn't return after being cancelled"};
		note_slow_game(dir, "stuck-" + std::to_string(std::time(nullptr)), g, true);
	};

	// the rounds so far (one report per line), and the games played in them
	const fs::path rounds_path = dir / "rounds.jsonl";
	std::vector<std::string> rounds = read_lines(rounds_path);
	long total_games = json::Value::parse(learn_status(cfg.dir))["games"].integer(0);

	int round_no = static_cast<int>(rounds.size());
	int session_games = 0, kept_nets = 0, kept_policies = 0;
	std::string last_round = "null";
	bool first_round = true;
	while(!stopped() && (first_round || session - elapsed() > 120)) {
		first_round = false;
		++round_no;
		const double round_left = std::min(session - elapsed(), 40.0 * 60.0);
		const double play_until = elapsed() + round_left * 0.7;
		const double round_until = elapsed() + round_left;
		Bot deck_bot{net_of(net_json), bot_policy(db, pol_json), guide, db.nonengine_timing()};
		deck_bot.book = deck_book;

		// 1. self-play matches, each game on disk as soon as it ends
		Recorder rec(db, scripts, pos_path, ex_path);
		// (and each game's non-engine cards, for the nightly non-engine values)
		rec.card_records(dir / "games.jsonl", {}, 0);
		int games = 0, wins = 0, finished = 0;
		std::mutex count_mu;
		const uint64_t round_seed = rng();
		// matches side by side (train_workers), each worker with its own dice and sided decks
		auto play_worker = [&](unsigned w) {
			std::mt19937_64 wr(round_seed + 7919ull * (w + 1));
			Siding sid(db);
			while(!stopped() && elapsed() < play_until) {
				const size_t opp = 1 + wr() % cfg.opponents.size();
				const std::string match = std::to_string(std::time(nullptr)) + "-" + std::to_string(w) + "-" + std::to_string(wr() % 100000);
				play_match(db, sid, decks, 0, opp, wr, [&](const Deck& dd, const Deck& od, bool deck_first, int game, double& zd) {
					if(stopped())
						return false;
					const std::string gid = match + "-g" + std::to_string(game);
					const uint64_t seed = wr();
					Game g = deck_first ? rec.play(dd, od, deck_bot, opp_bots[opp], seed, pc, gid, 1)
					                    : rec.play(od, dd, opp_bots[opp], deck_bot, seed, pc, gid, 2);
					if(g.stopped)
						return false;
					note_slow_game(dir, gid, g);
					zd = deck_first ? g.z0 : 1.0 - g.z0;
					std::string line;
					{
						std::lock_guard<std::mutex> lk(count_mu);
						++games;
						finished += g.finished ? 1 : 0;
						wins += zd > 0.5 ? 1 : 0;
						line = "Round " + std::to_string(round_no) + ": playing (" + std::to_string(games) + " games, deck won " +
						       std::to_string(wins) + (workers > 1 ? ", " + std::to_string(workers) + " at a time)" : ")");
					}
					report(line);
					return !stopped() && elapsed() < play_until;
				});
			}
		};
		run_workers(workers, play_worker);
		session_games += games;
		total_games += games;
		append_keep(pos_path, {}, 200000);  // the latest positions only
		append_keep(ex_path, {}, 60000);
		append_keep(dir / "games.jsonl", {}, 20000);
		if(stopped() && games == 0)
			break;

		// 2. training: the network...
		report("Round " + std::to_string(round_no) + ": training the network");
		std::vector<NetSample> samples;
		for(const auto& l : read_lines(pos_path)) {
			NetSample s;
			if(parse_net_sample(l, s))
				samples.push_back(std::move(s));
		}
		NetTrainConfig tc;
		tc.epochs = 40;
		tc.seed = rng();
		tc.stop = stopped;
		NetTrainResult nr = train_value_net(samples, net_json, tc, cfg.name + " round " + std::to_string(round_no));
		const bool net_passed = nr.ok && nr.net_logloss < nr.init_logloss - 0.002;
		// ...and the move policy (the deck's bot's searches)
		report("Round " + std::to_string(round_no) + ": training the move policy");
		std::vector<PolicyExample> tr, va;
		std::hash<std::string> h;
		for(const auto& l : read_lines(ex_path)) {
			PolicyExample e;
			std::string g;
			if(parse_example(l, e, g))
				(h(g) % 100 < 15 ? va : tr).push_back(std::move(e));
		}
		Policy cand(db);
		if(!pol_json.empty())
			cand.from_json(pol_json);
		double pol_before = 0, pol_after = 0;
		bool pol_passed = false;
		if(tr.size() >= 50 && va.size() >= 10 && !stopped()) {
			pol_before = cand.loss_of(va);
			cand.train(tr, 4, 0.05);
			pol_after = cand.loss_of(va);
			pol_passed = pol_after < pol_before - 0.002;
		}

		// 3. arena: what passed against what the deck has now, on the same deals
		double score = 0.5;
		int pairs = 0;
		bool kept = false;
		if((net_passed || pol_passed) && !stopped()) {
			const std::string new_net = net_passed ? nr.net_json : net_json;
			const std::string new_pol = pol_passed ? cand.to_json() : pol_json;
			Bot nb{net_of(new_net), bot_policy(db, new_pol), guide, db.nonengine_timing()};
			nb.book = deck_book;
			double sum = 0;
			PlayConfig apc = pc;
			apc.explore = 0;
			std::mutex arena_mu;
			int started = 0;
			const uint64_t arena_seed = rng();
			// deals side by side; at least 2, however long they take, then until the round's time is up
			auto arena_worker = [&](unsigned) {
				for(;;) {
					int k;
					{
						std::lock_guard<std::mutex> lk(arena_mu);
						if(stopped() || (started >= 2 && elapsed() >= round_until))
							return;
						k = started++;
					}
					std::mt19937_64 kr(arena_seed + 104729ull * (k + 1));
					const size_t opp = 1 + kr() % cfg.opponents.size();
					const bool deck_first = k % 2 == 0;
					const uint64_t seed = kr();
					auto z = [&](const Bot& b) {
						Game g = deck_first ? play_game(db, scripts, decks[0], decks[opp], seed, apc, b, opp_bots[opp], {})
						                    : play_game(db, scripts, decks[opp], decks[0], seed, apc, opp_bots[opp], b, {});
						return std::make_pair(deck_first ? g.z0 : 1.0 - g.z0, g.stopped);
					};
					auto zn = z(nb);
					if(zn.second)
						return;
					auto zo = z(deck_bot);
					if(zo.second)
						return;
					std::string line;
					{
						std::lock_guard<std::mutex> lk(arena_mu);
						sum += (zn.first - zo.first + 1) / 2;
						++pairs;
						score = sum / pairs;
						line = "Round " + std::to_string(round_no) + ": testing what it learned (" + std::to_string(pairs) +
						       " deals, score " + num(score).substr(0, 4) + ")";
					}
					report(line);
				}
			};
			run_workers(workers, arena_worker);
			kept = pairs >= 2 && score >= 0.5;
			if(kept) {
				if(net_passed) {
					net_json = new_net;
					write_text(net_path, net_json);
					++kept_nets;
				}
				if(pol_passed) {
					pol_json = new_pol;
					write_text(pol_path, pol_json);
					++kept_policies;
				}
			}
		}

		std::ostringstream r;
		r.imbue(std::locale::classic());
		r << "{\"round\":" << round_no << ",\"at\":" << std::time(nullptr) << ",\"games\":" << games << ",\"deck_wins\":" << wins
		  << ",\"finished\":" << finished << ",\"positions\":" << rec.positions << ",\"policy_examples\":" << rec.examples
		  << ",\"net\":{\"trained\":" << (nr.ok ? "true" : "false") << ",\"base_logloss\":" << num(nr.base_logloss)
		  << ",\"start_logloss\":" << num(nr.init_logloss) << ",\"logloss\":" << num(nr.net_logloss)
		  << ",\"passed\":" << (net_passed ? "true" : "false") << "},\"policy\":{\"examples\":" << tr.size() + va.size()
		  << ",\"start_logloss\":" << num(pol_before) << ",\"logloss\":" << num(pol_after) << ",\"passed\":" << (pol_passed ? "true" : "false")
		  << "},\"arena\":{\"pairs\":" << pairs << ",\"score\":" << num(score) << "},\"kept\":" << (kept ? "true" : "false") << "}";
		last_round = r.str();
		rounds.push_back(last_round);
		if(rounds.size() > 100)
			rounds.erase(rounds.begin());
		append_keep(rounds_path, {last_round}, 100);
		std::ostringstream st;
		st << "{\"name\":" << json::quote(cfg.name) << ",\"games\":" << total_games << ",\"updated\":" << std::time(nullptr)
		   << ",\"has_net\":" << (fs::exists(net_path) ? "true" : "false") << ",\"has_policy\":" << (fs::exists(pol_path) ? "true" : "false")
		   << ",\"rounds\":[";
		for(size_t i = 0; i < rounds.size(); ++i)
			st << (i ? "," : "") << rounds[i];
		st << "]}";
		write_text(dir / "learn.json", st.str());
	}
	report("idle");
	std::ostringstream out;
	out << "{\"games\":" << session_games << ",\"total_games\":" << total_games << ",\"rounds\":" << round_no
	    << ",\"kept_networks\":" << kept_nets << ",\"kept_policies\":" << kept_policies << ",\"cancelled\":" << (stopped() ? "true" : "false")
	    << ",\"last_round\":" << last_round << ",\"status\":" << learn_status(cfg.dir) << "}";
	return out.str();
}

namespace {

// A counter file ({"key": n, ...}) in a session's folder, read and written whole.
long counter(const fs::path& p, const char* key) { return json::Value::parse(read_text(p))[key].integer(0); }

}  // namespace

std::string contribute_selfplay(const CardDB& db, ScriptCache& scripts, const ContributeConfig& cfg) {
	const fs::path dir(cfg.dir);
	std::error_code ec;
	fs::create_directories(dir, ec);
	if(cfg.decks.size() < 2)
		return "{\"error\":\"the format's decks are missing (update the engine)\"}";
	auto stopped = [&] { return cfg.cancel && cfg.cancel->load(); };
	const auto t0 = Clock::now();
	const double session = std::max(1.0, cfg.minutes) * 60.0;
	auto elapsed = [&] { return std::chrono::duration<double>(Clock::now() - t0).count(); };

	std::vector<Deck> decks;
	std::vector<std::shared_ptr<const PieceGuide>> guides;
	for(const auto& d : cfg.decks) {
		decks.push_back(d.deck);
		auto lib = playable_by(db, d.deck, cfg.pool);
		sort_library(lib, 2000);
		guides.push_back(lib.empty() ? nullptr : std::make_shared<PieceGuide>(std::move(lib), &db));
	}
	auto policy = bot_policy(db, cfg.base_policy);
	// each deck's opening book, when the app has it (going first, its settled lines)
	std::vector<std::shared_ptr<const OpeningBook>> books;
	for(const auto& d : cfg.decks)
		books.push_back(book_for(db, cfg.books, d.name));
	PlayConfig pc;
	pc.iterations = cfg.iterations;
	pc.max_turns = cfg.turns;
	pc.explore = 0.25;
	pc.explore_moves = 2;
	pc.stop = cfg.cancel;
	pc.max_seconds = game_seconds();
	const unsigned workers = train_workers();
	pc.threads = threads_per_game(workers);
	std::string last_phase = "Playing the format's games";
	std::mutex phase_mu;  // (pc.tick reads it from the game's watchdog thread)
	auto last_tick = Clock::now();
	pc.move_limit = move_limit();
	pc.tick = [&](double move_s, bool stuck) {
		std::string phase;
		{
			// (every game's watchdog calls this: one report a second for them all)
			std::lock_guard<std::mutex> lk(phase_mu);
			if(std::chrono::duration<double>(Clock::now() - last_tick).count() < 1)
				return;
			last_tick = Clock::now();
			phase = last_phase;
		}
		if(stuck)
			phase = "A training game got stuck: close the app and start the session again (its finished games are saved)";
		else if(move_s > 20)
			phase += " (a move has been running for " + std::to_string(static_cast<int>(move_s)) + " s)";
		if(cfg.progress)
			cfg.progress(phase, static_cast<int>(std::min(elapsed(), session)), static_cast<int>(session));
	};
	pc.on_stuck = [&](const std::string& replay) {
		Game g;
		g.replay = replay;
		g.last_moves = {"stuck: a move didn't return after being cancelled"};
		note_slow_game(dir, "stuck-" + std::to_string(std::time(nullptr)), g, true);
	};
	Siding siding(db);
	std::mt19937_64 rng(cfg.seed ^ static_cast<uint64_t>(std::time(nullptr)));
	Recorder rec(db, scripts, dir / "positions.jsonl", dir / "policy_examples.jsonl");
	// the non-engine cards too, as the nightly self-play records them (--games-out, --ne-out with
	// --ne-explore 0.15): their values and timing learn from these games as well
	rec.card_records(dir / "games.jsonl", dir / "ne.jsonl", 0.15);
	const fs::path status = dir / "status.json";
	long total = counter(status, "games");
	int games = 0;
	std::mutex count_mu;
	const uint64_t base_seed = rng();
	// matches side by side (train_workers), each worker with its own dice and sided decks
	auto worker = [&](unsigned w) {
		std::mt19937_64 wr(base_seed + 7919ull * (w + 1));
		Siding sid(db);
		while(!stopped() && elapsed() < session) {
			// the nightly run's pairings: two of the format's decks at random (a mirror now and then)
			const size_t a = wr() % decks.size(), b = wr() % decks.size();
			const std::string match = "pc-" + std::to_string(std::time(nullptr)) + "-" + std::to_string(w) + "-" + std::to_string(wr() % 100000);
			play_match(db, sid, decks, a, b, wr, [&](const Deck& da, const Deck& dbk, bool a_first, int game, double& za) {
				if(stopped())
					return false;
				Bot ba{db.value_net(), policy, guides[a], db.nonengine_timing()}, bb{db.value_net(), policy, guides[b], db.nonengine_timing()};
				ba.book = books[a];
				bb.book = books[b];
				const std::string gid = match + "-g" + std::to_string(game);
				const uint64_t seed = wr();
				Game g = a_first ? rec.play(da, dbk, ba, bb, seed, pc, gid, 3) : rec.play(dbk, da, bb, ba, seed, pc, gid, 3);
				if(g.stopped)
					return false;
				note_slow_game(dir, gid, g);
				za = a_first ? g.z0 : 1.0 - g.z0;
				std::string line;
				{
					std::lock_guard<std::mutex> lk(count_mu);
					++games;
					++total;
					write_text(status, "{\"games\":" + std::to_string(total) + ",\"updated\":" + std::to_string(std::time(nullptr)) + "}");
					line = "Playing the format's games (" + std::to_string(games) + " this session, " + std::to_string(total) + " in all" +
					       (workers > 1 ? ", " + std::to_string(workers) + " at a time)" : ")");
				}
				{
					std::lock_guard<std::mutex> lk(phase_mu);
					last_phase = line;
				}
				if(cfg.progress)
					cfg.progress(line, static_cast<int>(std::min(elapsed(), session)), static_cast<int>(session));
				return !stopped() && elapsed() < session;
			});
		}
	};
	run_workers(workers, worker);
	// the folder keeps the latest games (the app uploads them as they come)
	append_keep(dir / "positions.jsonl", {}, 200000);
	append_keep(dir / "policy_examples.jsonl", {}, 60000);
	append_keep(dir / "games.jsonl", {}, 20000);
	append_keep(dir / "ne.jsonl", {}, 100000);
	if(cfg.progress)
		cfg.progress("idle", 0, 0);
	return "{\"games\":" + std::to_string(games) + ",\"total_games\":" + std::to_string(total) + ",\"positions\":" +
	       std::to_string(rec.positions) + ",\"policy_examples\":" + std::to_string(rec.examples) + ",\"cancelled\":" +
	       (stopped() ? "true" : "false") + "}";
}

std::string arena_candidates(const CardDB& db, ScriptCache& scripts, const ArenaConfig& cfg) {
	const fs::path dir(cfg.dir);
	std::error_code ec;
	fs::create_directories(dir, ec);
	if(cfg.decks.size() < 2)
		return "{\"error\":\"the format's decks are missing (update the engine)\"}";
	auto stopped = [&] { return cfg.cancel && cfg.cancel->load(); };
	const auto t0 = Clock::now();
	const double session = std::max(1.0, cfg.minutes) * 60.0;
	auto elapsed = [&] { return std::chrono::duration<double>(Clock::now() - t0).count(); };
	std::vector<Deck> decks;
	std::vector<std::shared_ptr<const PieceGuide>> guides;
	for(const auto& d : cfg.decks) {
		decks.push_back(d.deck);
		auto lib = playable_by(db, d.deck, cfg.pool);
		sort_library(lib, 2000);
		guides.push_back(lib.empty() ? nullptr : std::make_shared<PieceGuide>(std::move(lib), &db));
	}
	// the current bots' parts, and each candidate's bot: the current one with that part replaced
	auto cur_policy = bot_policy(db, cfg.base_policy);
	struct Cand {
		ArenaPart part;
		std::shared_ptr<const ValueNet> net;
		std::shared_ptr<const Policy> policy;
		std::shared_ptr<const NeTiming> timing;
		std::shared_ptr<const EvalParams> params;
		int pairs = 0;
		double sum = 0;
	};
	std::vector<Cand> cands;
	std::string skipped;
	for(const auto& p : cfg.parts) {
		Cand c{p, db.value_net(), cur_policy, db.nonengine_timing(), nullptr};
		bool ok = true;
		if(p.part == "value_net" || p.part == "value_net_half") {
			c.net = net_of(p.model);
			ok = c.net != nullptr;
		} else if(p.part == "policy") {
			c.policy = bot_policy(db, p.model);
			ok = c.policy != nullptr;
		} else if(p.part == "nonengine_timing") {
			auto t = std::make_shared<NeTiming>();
			ok = t->parse(p.model);
			c.timing = t;
		} else if(p.part == "eval_params") {
			auto e = std::make_shared<EvalParams>();
			ok = e->parse(p.model, nullptr);
			c.params = e;
		} else {
			ok = false;
		}
		if(ok)
			cands.push_back(std::move(c));
		else
			skipped += (skipped.empty() ? "" : ", ") + p.part;
	}
	if(cands.empty())
		return "{\"error\":\"no new bots to test right now\",\"skipped\":" + json::quote(skipped) + "}";
	PlayConfig pc;
	pc.iterations = cfg.iterations;
	pc.max_turns = cfg.turns;
	pc.stop = cfg.cancel;
	pc.max_seconds = game_seconds();
	pc.move_limit = move_limit();
	const unsigned workers = train_workers();
	pc.threads = threads_per_game(workers);
	pc.on_stuck = [&](const std::string& replay) {
		Game g;
		g.replay = replay;
		g.last_moves = {"stuck: a move didn't return after being cancelled"};
		note_slow_game(dir, "stuck-" + std::to_string(std::time(nullptr)), g, true);
	};
	std::mutex mu;  // the candidates' counts, the file, the progress line
	std::string line = "Testing new bots";
	auto last_tick = Clock::now();
	pc.tick = [&](double move_s, bool stuck) {
		std::string phase;
		{
			std::lock_guard<std::mutex> lk(mu);
			if(std::chrono::duration<double>(Clock::now() - last_tick).count() < 1)
				return;
			last_tick = Clock::now();
			phase = line;
		}
		if(stuck)
			phase = "A test game got stuck: close the app and start the session again (its finished pairs are saved)";
		else if(move_s > 20)
			phase += " (a move has been running for " + std::to_string(static_cast<int>(move_s)) + " s)";
		if(cfg.progress)
			cfg.progress(phase, static_cast<int>(std::min(elapsed(), session)), static_cast<int>(session));
	};
	std::mt19937_64 rng(cfg.seed ^ static_cast<uint64_t>(std::time(nullptr)));
	const uint64_t base_seed = rng();
	int pairs = 0;
	auto worker = [&](unsigned w) {
		std::mt19937_64 wr(base_seed + 104729ull * (w + 1));
		while(!stopped() && elapsed() < session) {
			// the part with the fewest pairs this session
			size_t k = 0;
			{
				std::lock_guard<std::mutex> lk(mu);
				for(size_t i = 1; i < cands.size(); ++i)
					if(cands[i].pairs < cands[k].pairs)
						k = i;
				++cands[k].pairs;  // (taken: the next worker tests another part)
			}
			const Cand& c = cands[k];
			const size_t ia = wr() % decks.size(), ib = wr() % decks.size();
			const uint64_t seed = wr();
			double score = 0;
			bool done = true;
			for(int g = 0; g < 2 && done; ++g) {
				// the same decks and shuffle twice: the new bot first, then second
				const bool new_first = g == 0;
				const Bot nb0{c.net, c.policy, guides[ia], c.timing, c.params, c.params != nullptr};
				const Bot ob0{db.value_net(), cur_policy, guides[ia], db.nonengine_timing(), nullptr, false};
				const Bot nb1{c.net, c.policy, guides[ib], c.timing, c.params, c.params != nullptr};
				const Bot ob1{db.value_net(), cur_policy, guides[ib], db.nonengine_timing(), nullptr, false};
				Game r = play_game(db, scripts, decks[ia], decks[ib], seed, pc, new_first ? nb0 : ob0, new_first ? ob1 : nb1,
				                   [](LiveDuel&) {});
				if(r.stopped) {
					done = false;
					break;
				}
				note_slow_game(dir, "arena-" + c.part.part, r);
				score += new_first ? r.z0 : 1.0 - r.z0;
			}
			std::lock_guard<std::mutex> lk(mu);
			if(!done) {
				--cands[k].pairs;
				break;
			}
			cands[k].sum += score / 2;
			++pairs;
			std::ostringstream o;
			o.imbue(std::locale::classic());
			o << "{\"part\":" << json::quote(c.part.part) << ",\"hash\":" << json::quote(c.part.hash) << ",\"pair\":" << score / 2
			  << ",\"at\":" << std::time(nullptr) << "}";
			std::ofstream(dir / "arena_pairs.jsonl", std::ios::app | std::ios::binary) << o.str() << "\n";
			line = "Testing new bots (" + std::to_string(pairs) + " pairs of games this session" +
			       (workers > 1 ? ", " + std::to_string(workers) + " games at a time)" : ")");
			if(cfg.progress)
				cfg.progress(line, static_cast<int>(std::min(elapsed(), session)), static_cast<int>(session));
		}
	};
	run_workers(workers, worker);
	if(cfg.progress)
		cfg.progress("idle", 0, 0);
	std::ostringstream o;
	o.imbue(std::locale::classic());
	o << "{\"pairs\":" << pairs << ",\"parts\":[";
	for(size_t i = 0; i < cands.size(); ++i)
		o << (i ? "," : "") << "{\"part\":" << json::quote(cands[i].part.part) << ",\"pairs\":" << cands[i].pairs
		  << ",\"score\":" << (cands[i].pairs ? cands[i].sum / cands[i].pairs : 0.5) << "}";
	o << "],\"skipped\":" << json::quote(skipped) << ",\"cancelled\":" << (stopped() ? "true" : "false") << "}";
	return o.str();
}

std::string deepen_lines(const CardDB& db, ScriptCache& scripts, const DeepenConfig& cfg) {
	// going second too: against the real end boards the engine pack has
	const std::vector<Scenario> end_boards = cfg.end_boards.empty() ? std::vector<Scenario>{} : load_end_boards(cfg.end_boards);
	const fs::path dir(cfg.dir);
	std::error_code ec;
	fs::create_directories(dir / "newpieces", ec);
	if(cfg.decks.empty())
		return "{\"error\":\"no decks to search\"}";
	auto stopped = [&] { return cfg.cancel && cfg.cancel->load(); };
	const auto t0 = Clock::now();
	const double session = std::max(1.0, cfg.minutes) * 60.0;
	auto elapsed = [&] { return std::chrono::duration<double>(Clock::now() - t0).count(); };
	const fs::path status = dir / "status.json";
	long total_hands = counter(status, "hands"), total_pieces = counter(status, "pieces");
	std::mt19937_64 rng(cfg.seed ^ static_cast<uint64_t>(std::time(nullptr)));
	int batches = 0, hands = 0, pieces = 0;
	size_t next = rng() % cfg.decks.size();
	while(!stopped() && elapsed() < session) {
		// one batch: a few opening hands of one deck, searched deeply, saved when done
		const auto& d = cfg.decks[next];
		next = (next + 1) % cfg.decks.size();
		auto res = build_reference(db, scripts, d.deck, cfg.hands_per_batch, cfg.iterations, rng(), cfg.cancel, [&](int done, int total) {
			if(cfg.progress)
				cfg.progress("Searching " + d.name + ": hand " + std::to_string(done + 1) + " of " + std::to_string(total) + " (" +
				             std::to_string(hands) + " hands this session)",
				             static_cast<int>(std::min(elapsed(), session)), static_cast<int>(session));
		}, nullptr, end_boards.empty() ? nullptr : &end_boards, 0.4);
		if(stopped())
			break;  // a batch cut short: its lines may be the worse half of the hands
		const int lines = static_cast<int>(res.samples.size());
		if(!res.library.empty()) {
			const std::string name = std::to_string(std::time(nullptr)) + "-" + std::to_string(rng() % 100000) + ".json";
			write_text(dir / "newpieces" / name,
			           "{\"lines\":" + std::to_string(lines) + ",\"pieces\":" + library_json(db, res.library, lines) + "}");
		}
		++batches;
		hands += cfg.hands_per_batch;
		pieces += static_cast<int>(res.library.size());
		total_hands += cfg.hands_per_batch;
		total_pieces += static_cast<long>(res.library.size());
		write_text(status, "{\"hands\":" + std::to_string(total_hands) + ",\"pieces\":" + std::to_string(total_pieces) +
		                       ",\"updated\":" + std::to_string(std::time(nullptr)) + "}");
	}
	if(cfg.progress)
		cfg.progress("idle", 0, 0);
	return "{\"batches\":" + std::to_string(batches) + ",\"hands\":" + std::to_string(hands) + ",\"pieces\":" + std::to_string(pieces) +
	       ",\"total_hands\":" + std::to_string(total_hands) + ",\"cancelled\":" + (stopped() ? "true" : "false") + "}";
}

}  // namespace ygoe
