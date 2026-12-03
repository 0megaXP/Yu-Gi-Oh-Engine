// Machine-learning commands: self-play data, combo libraries, the move policy, and comparing
// learned networks and policies. See tools/ml/README.md.
//
//   ygoe-cli selfplay <a.ydk> [<b.ydk> ...] --games N --out positions.jsonl [--seed S]
//            [--iterations 300] [--turns 14] [--net value_net.json|none]
//            [--libraries DIR] [--pieces phone_pieces.json] [--policy policy.json|none] [--phone-policy p.json]
//            [--explore 0.25] [--explore-moves 2] [--bo3 1] [--starts starts.jsonl] [--start-share 0.25]
//            [--boards end_boards.jsonl] [--board-share 0.15]
//            [--policy-out examples.jsonl] [--choice-explore 0.2]
//     Bots play each other (random deck pairs from the list). With --bo3 a pairing is a match:
//     game 1 with a coin flip for who goes first, then the loser chooses first or second (by the
//     measured rates, --choice-explore 0.2 of the choices turned around), games 2 and 3 with
//     both decks sided for the matchup (side.h) until someone has won two. With --starts, a
//     share of the games starts from a real game's position instead (the engine's follow_replay writes
//     them when the app follows a YGO Omega replay, and the app uploads them). The bots get the decks' combo pieces (--libraries: DIR/<deck
//     name>.json, from `ygoe-cli library`) and the move policy, and explore a little early on.
//     At each Main Phase decision (a few per turn) the position is written twice, once from each
//     player's side: the value network's features, the hand-written raw value, and the result z:
//     1 / 0 for a finished game, and for a game cut at --turns the current evaluator's win chance
//     there (cards in hand, board and GY count, not only LP). tools/ml/train.py learns from them.
//     With --policy-out, the bots' searches are written as move-policy examples: every option's
//     features and the share of the search's visits it got (`ygoe-cli policy-train` learns them).
//
//   ygoe-cli arena <a.ydk> [<b.ydk> ...] --games N --net new.json [--vs old.json|none]
//            [--policy new_policy.json] [--vs-policy old_policy.json|none] [--libraries DIR] ...
//            [--params new.json] [--vs-params old.json|none]
//            [--iterations 300] [--turns 14] [--seed S] [--out result.json]
//     The same bots, one with the new network and policy, one with the old: every deal is played
//     twice, the same decks and shuffles, the two bots swapping seats (that cancels most of the
//     luck of the draw). Prints the share of points the new bot scored (a win 1, a draw 0.5, a
//     game cut at --turns by the evaluator's win chance) and writes each pair's score.
//
//   ygoe-cli library <deck.ydk> --out lib.json [--hands 40] [--iterations 1500] [--seed S] [--pieces p.json]
//                    [--pool pool.json --new-out new.json] [--max-pieces 400]
//     Combo pieces for a deck's bot: the best lines of many opening hands found by deep search
//     (reference.h), with those of the format's shared pool the deck can play (--pool: what
//     every deck's earlier runs found; --new-out writes this run's for it), the most played
//     kept, plus the pieces of --pieces (the app's, from replays and videos) the deck can play.
//
//   ygoe-cli pool-merge <pool.json> <new.json> [...] --out pool.json [--decks <dir>] [--app-out <file>]
//     The shared pool with the run's new pieces added (the same piece counts its lines together).
//
//   ygoe-cli policy-train <examples.jsonl> [...] --out policy.json [--init policy.json] [--epochs 4] [--report r.json]
//     Trains the move policy on self-play examples; 15% of the games are held out, and the report
//     gives their log-loss with the rule prior alone, the starting policy and the trained one.
#include <algorithm>
#include <filesystem>
#include <ctime>
#include <unistd.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "carddb.h"
#include "deck.h"
#include "duel.h"
#include "eval_params.h"
#include "evaluate.h"
#include "json.h"
#include "live.h"
#include "nonengine.h"
#include "ocgapi_constants.h"
#include "pieces.h"
#include "policy.h"
#include "profile.h"
#include "reference.h"
#include "side.h"
#include "selfplay.h"
#include "teach.h"
#include "valuenet.h"

namespace ygoe {

namespace {

using Opts = std::map<std::string, std::string>;

std::string opt_get(const Opts& opt, const std::string& k, const std::string& def) {
	auto it = opt.find(k);
	return it == opt.end() ? def : it->second;
}

std::string read_file(const std::string& path) {
	std::ifstream f(path);
	if(!f)
		return "";
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

std::shared_ptr<const ValueNet> net_from(const std::string& path, const CardDB& db, std::string& err) {
	if(path.empty())
		return db.value_net();
	if(path == "none")
		return nullptr;
	auto n = std::make_shared<ValueNet>();
	if(!n->load_file(path, &err))
		return nullptr;
	return n;
}

// The policy a bot uses: `path` ("" the data folder's, "none" none) plus the app's (`phone`).
std::shared_ptr<const Policy> policy_from(const std::string& path, const std::string& phone, const CardDB& db) {
	std::shared_ptr<Policy> p;
	// the self-play policy at Policy::kSelfPlayScale, as every search in the engine uses it
	if(path.empty()) {
		if(db.policy()) {
			p = std::make_shared<Policy>(db);
			p->add(*db.policy(), Policy::kSelfPlayScale);
		}
	} else if(path != "none") {
		Policy q(db);
		if(q.from_json(read_file(path)) && q.trained()) {
			p = std::make_shared<Policy>(db);
			p->add(q, Policy::kSelfPlayScale);
		}
	}
	if(!phone.empty()) {
		Policy ph(db);
		if(ph.from_json(read_file(phone)) && ph.trained()) {
			if(!p)
				p = std::make_shared<Policy>(db);
			p->add(ph);
		}
	}
	return p;
}

std::string base_name(const std::string& path) {
	std::string b = path.substr(path.find_last_of("/\\") + 1);
	auto dot = b.rfind('.');
	return dot == std::string::npos ? b : b.substr(0, dot);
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

struct Decks {
	std::vector<Deck> decks;
	std::vector<std::shared_ptr<const PieceGuide>> guides;
};

bool load_decks(const std::vector<std::string>& paths, const CardDB& db, const Opts& opt, Decks& out) {
	std::string err;
	const std::string dir = opt_get(opt, "libraries", "");
	std::vector<LibraryPiece> phone;
	if(opt.count("pieces"))
		phone = parse_library(db, read_file(opt.at("pieces")));
	for(const auto& p : paths) {
		Deck d;
		if(!load_ydk(p, d, &err)) {
			std::fprintf(stderr, "%s\n", err.c_str());
			return false;
		}
		std::vector<LibraryPiece> lib;
		if(!dir.empty()) {
			std::string text = read_file(dir + "/" + base_name(p) + ".json");
			if(!text.empty())
				lib = parse_library(db, text);
		}
		auto more = playable_by(db, d, phone);
		lib.insert(lib.end(), more.begin(), more.end());
		out.guides.push_back(lib.empty() ? nullptr : std::make_shared<PieceGuide>(std::move(lib), &db));
		out.decks.push_back(std::move(d));
	}
	return true;
}

// Evaluator settings for a bot (eval_params.h): a file, or "none" (all off).
std::shared_ptr<const EvalParams> params_from(const std::string& path) {
	auto p = std::make_shared<EvalParams>();
	if(path.empty() || path == "none")
		return p;
	std::ifstream f(path);
	std::stringstream ss;
	ss << f.rdbuf();
	std::string err;
	if(!p->parse(ss.str(), &err))
		std::fprintf(stderr, "%s: %s (settings off)\n", path.c_str(), err.c_str());
	return p;
}

std::shared_ptr<const NeTiming> timing_from(const std::string& path, const CardDB& db) {
	if(path.empty())
		return db.nonengine_timing();
	if(path == "none")
		return nullptr;
	auto t = std::make_shared<NeTiming>();
	if(!t->parse(read_file(path)))
		return nullptr;
	return t;
}

// A real game's position to start from (follow_replay writes them as "kind":"start").
struct Start {
	Scenario sc;
	int turn = 1;
};

std::vector<Start> load_starts(const std::string& path) {
	std::vector<Start> out;
	std::ifstream in(path);
	std::string line;
	while(std::getline(in, line)) {
		if(line.find("\"kind\":\"start\"") == std::string::npos)
			continue;
		std::string err;
		auto v = json::Value::parse(line, &err);
		if(!v.is_object())
			continue;
		Scenario sc;
		bool ok = true;
		for(int p = 0; p < 2; ++p) {
			const auto& d = v["decks"][static_cast<size_t>(p)];
			for(const auto& c : d["main"].items())
				sc.decks[p].main.push_back(static_cast<uint32_t>(c.integer()));
			for(const auto& c : d["extra"].items())
				sc.decks[p].extra.push_back(static_cast<uint32_t>(c.integer()));
			for(const auto& c : v["hand"][static_cast<size_t>(p)].items())
				sc.hand[p].push_back(static_cast<uint32_t>(c.integer()));
			sc.hand_size[p] = static_cast<size_t>(v["hand_size"][static_cast<size_t>(p)].integer(0));
			sc.hand_known[p] = sc.hand[p].size() == sc.hand_size[p];
			sc.lp[p] = static_cast<uint32_t>(std::max<int64_t>(1, v["lp"][static_cast<size_t>(p)].integer(8000)));
			for(const auto& c : v["placed"][static_cast<size_t>(p)].items()) {
				PlacedCard pc;
				pc.code = static_cast<uint32_t>(c["c"].integer());
				pc.loc = static_cast<uint32_t>(c["l"].integer());
				pc.seq = static_cast<uint32_t>(c["s"].integer());
				pc.pos = static_cast<uint32_t>(c["p"].integer());
				sc.placed[p].push_back(pc);
			}
			ok = ok && !sc.decks[p].main.empty();
		}
		if(ok)
			out.push_back({std::move(sc), static_cast<int>(v["turn"].integer(2))});
	}
	return out;
}

// One self-play position, from one side.
struct Pos {
	std::vector<float> f;
	double raw;
	uint8_t me;
	uint32_t turn;
	std::vector<uint32_t> c;  // card features (Evaluator::card_ids)
};

// The nightly self-play and arena: a move past 120 s (YGOE_MOVE_SECONDS) is cancelled, and a
// move that still doesn't return after that (stuck: in the rules core, or a loop that doesn't
// stop on the cancel) is written as a replay to $YGOE_STUCK_DIR (default "stuck"), which the
// workflow uploads (ci-stuck-*); the process's own time limit then ends it.
static void ci_watchdog(PlayConfig& pc) {
	const char* e = std::getenv("YGOE_MOVE_SECONDS");
	pc.move_limit = e ? std::atof(e) : 120.0;
	pc.on_stuck = [](const std::string& replay) {
		const char* d = std::getenv("YGOE_STUCK_DIR");
		const std::filesystem::path dir = d && *d ? d : "stuck";
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		const auto f = dir / ("stuck-" + std::to_string(std::time(nullptr)) + "-" + std::to_string(::getpid()) + ".json");
		std::ofstream(f) << replay << "\n";
		std::fprintf(stderr, "stuck: a move didn't return after being cancelled; the game is in %s\n", f.string().c_str());
	};
}

// Writes a game's positions; z from player 0's result.
int write_positions(std::ofstream& out, const std::vector<Pos>& pos, const Game& g, const std::string& game, const char* src) {
	int n = 0;
	int idx[2] = {0, 0};
	for(const auto& p : pos) {
		const double z = p.me == 0 ? g.z0 : 1.0 - g.z0;
		out << "{\"z\":" << z << ",\"fin\":" << (g.finished ? 1 : 0) << ",\"raw\":" << p.raw << ",\"turn\":" << p.turn
		    << ",\"me\":" << int(p.me) << ",\"i\":" << idx[p.me]++ << ",\"game\":" << json::quote(game);
		if(src)
			out << ",\"src\":\"" << src << "\"";
		out << ",\"f\":[";
		for(size_t i = 0; i < p.f.size(); ++i)
			out << (i ? "," : "") << p.f[i];
		out << "],\"c\":[";
		for(size_t i = 0; i < p.c.size(); ++i)
			out << (i ? "," : "") << p.c[i];
		out << "]}\n";
		++n;
	}
	out.flush();
	return n;
}

}  // namespace

int run_selfplay(const std::vector<std::string>& decks_paths, const CardDB& db, ScriptCache& scripts, const Opts& opt) {
	auto get = [&](const std::string& k, const std::string& def) { return opt_get(opt, k, def); };
	std::string err;
	Decks dk;
	if(!load_decks(decks_paths, db, opt, dk))
		return 1;
	const auto& decks = dk.decks;
	const int games = std::stoi(get("games", "4"));
	PlayConfig pc;
	pc.max_seconds = 900;  // a game the bots keep repeating something in is cut, not waited for
	pc.iterations = std::stoi(get("iterations", "300"));
	pc.max_turns = std::stoi(get("turns", "14"));
	ci_watchdog(pc);
	pc.explore = std::stod(get("explore", "0"));
	pc.explore_moves = std::stoi(get("explore-moves", "2"));
	const bool bo3 = get("bo3", "0") != "0";
	// the loser of a match's game chooses to go first or second (nonengine.h choose_first); this
	// share of the choices is turned around, so both keep being measured
	const double choice_explore = std::stod(get("choice-explore", "0.2"));
	const uint64_t seed = std::stoull(get("seed", "1"));
	auto net = net_from(get("net", ""), db, err);
	if(!err.empty()) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	auto policy = policy_from(get("policy", ""), get("phone-policy", ""), db);
	auto timing = timing_from(get("ne-timing", ""), db);
	pc.ne_explore = std::stod(get("ne-explore", "0"));
	std::unique_ptr<std::ofstream> ne_out, games_out;
	if(opt.count("ne-out"))
		ne_out = std::make_unique<std::ofstream>(opt.at("ne-out"), std::ios::app);
	if(opt.count("games-out"))
		games_out = std::make_unique<std::ofstream>(opt.at("games-out"), std::ios::app);
	// each deck's non-engine cards (nonengine.h), by its address
	std::map<const Deck*, std::vector<NeCard>> ne_of;
	auto nonengine = [&](const Deck& d) -> const std::vector<NeCard>& {
		auto it = ne_of.find(&d);
		if(it == ne_of.end())
			it = ne_of.emplace(&d, classify_nonengine(db, d)).first;
		return it->second;
	};
	std::vector<Start> starts;
	if(opt.count("starts"))
		starts = load_starts(opt.at("starts"));
	// (few start positions: a smaller share, so one position isn't played over and over and
	// weighed far more than any other in training; the full share from 50 of them)
	const double start_share = starts.empty() ? 0.0
	                                          : std::stod(get("start-share", "0.25")) * std::min(1.0, starts.size() / 50.0);
	// --boards end_boards.jsonl: real end boards (the start of turn 2 in the app's games, the cards
	// nobody saw left out). A share of the games starts there: the player going first is the format
	// deck the board's cards come from (the most cards in common, at least half of them), the one
	// going second any format deck; the hands they hold are drawn from their decks.
	struct BoardStart {
		Scenario sc;
		size_t first = 0;  // the format deck that left the board
	};
	std::vector<BoardStart> board_starts;
	if(opt.count("boards")) {
		for(auto& sc : load_end_boards(opt.at("boards"))) {
			std::vector<uint32_t> seen;
			for(const auto& c : sc.placed[1])
				if(c.code != 4206964)  // (the stand-in for a face-down card nobody saw)
					seen.push_back(db.script_id(c.code));
			if(seen.size() < 2)
				continue;
			size_t best = SIZE_MAX, best_n = 0;
			for(size_t i = 0; i < decks.size(); ++i) {
				std::set<uint32_t> has;
				for(auto* l : {&decks[i].main, &decks[i].extra})
					for(auto c : *l)
						has.insert(db.script_id(c));
				size_t n = 0;
				for(auto c : seen)
					n += has.count(c);
				if(n > best_n) {
					best_n = n;
					best = i;
				}
			}
			if(best != SIZE_MAX && best_n * 2 >= seen.size())
				board_starts.push_back({std::move(sc), best});
		}
	}
	const double board_share = board_starts.empty() ? 0.0 : std::stod(get("board-share", "0.15"));
	std::ofstream out(get("out", "positions.jsonl"), std::ios::app);
	// --queue-out FILE: positions to ask Filippo about ({"kind":"qgame"} lines, teach.h), from a
	// --queue-share of the games (default all)
	std::unique_ptr<std::ofstream> queue_out;
	if(opt.count("queue-out"))
		queue_out = std::make_unique<std::ofstream>(opt.at("queue-out"), std::ios::app);
	const double queue_share = std::stod(get("queue-share", "1"));
	int queued = 0;
	std::unique_ptr<std::ofstream> pol_out;
	if(opt.count("policy-out"))
		pol_out = std::make_unique<std::ofstream>(opt.at("policy-out"), std::ios::app);
	Policy features_of(db);  // only its features() (untrained)
	std::mt19937_64 rng(seed);
	Siding siding(db);
	std::printf("%zu decks, %d with combo pieces; policy %s; %zu start positions\n", decks.size(),
	            static_cast<int>(std::count_if(dk.guides.begin(), dk.guides.end(), [](auto& g) { return g != nullptr; })),
	            policy ? "yes" : "no", starts.size());
	if(!starts.empty())
		std::printf("%zu real start positions: %.1f%% of the games start there\n", starts.size(), start_share * 100);
	if(opt.count("boards"))
		std::printf("%zu real end boards to start from (%.0f%% of the games)\n", board_starts.size(), board_share * 100);
	int written = 0, examples = 0;
	auto t0 = std::chrono::steady_clock::now();
	for(int gi = 0; gi < games; ++gi) {
		std::uniform_real_distribution<double> unit(0, 1);
		const std::string match_id = std::to_string(seed) + "-" + std::to_string(gi);
		// the search's visits at the bots' decisions, as policy examples
		int game_examples = 0;
		std::string game_id;
		LiveDuel::SearchHook hook;
		LiveDuel* current = nullptr;
		if(pol_out)
			hook = [&](const Decision& d, const SearchOutput& so) {
				if(d.minor || d.options.size() < 2 || game_examples >= 40 || !current)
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
				o << "{\"g\":" << json::quote(game_id) << ",\"o\":[";
				for(size_t i = 0; i < d.options.size(); ++i) {
					std::vector<uint32_t> f;
					features_of.features(d, d.options[i], c, f);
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
				o << "]}\n";
				*pol_out << o.str();
				++game_examples;
				++examples;
			};

		// one game: positions recorded and written; returns the result
		auto one = [&](const Deck& d0, const Deck& d1, const Bot& b0, const Bot& b1, uint64_t gseed, const PlayConfig& gpc,
		               const std::string& gid, const char* src) {
			Evaluator base(db, d0, d1);
			base.set_value_net(nullptr);  // base values without the network (it learns a correction)
			std::vector<Pos> pos;
			uint32_t last_turn = 0;
			int this_turn = 0;
			game_id = gid;
			game_examples = 0;
			// non-engine cards each player had in hand early (turns 1-4), and the chances to use one
			std::set<uint32_t> seen[2];
			struct NeChance {
				uint8_t player;
				std::vector<float> f;
				bool used;
			};
			std::vector<NeChance> chances;
			PlayConfig gpc2 = gpc;
			if(ne_out)
				gpc2.ne_hook = [&](uint8_t player, const std::vector<float>& f, bool used) { chances.push_back({player, f, used}); };
			auto record = [&](LiveDuel& live) {
				Board b = live.duel().board();
				if(!gpc.start && b.turn <= 4)
					for(uint8_t p = 0; p < 2; ++p)
						for(const auto& c : b.hand[p])
							if(c.code)
								seen[p].insert(c.code);
				b.turn += static_cast<uint32_t>(gpc.turn_offset);
				if(b.turn != last_turn) {
					last_turn = b.turn;
					this_turn = 0;
				}
				if(++this_turn > 6)
					return;  // a few per turn is enough (they are much alike)
				const uint8_t next = static_cast<uint8_t>(1 - b.turn_player);
				for(uint8_t me = 0; me < 2; ++me) {
					auto ev = base.evaluate(b, me, next);
					pos.push_back({base.features(b, me, next, ev.value), ev.raw, me, b.turn, base.card_ids(b, me)});
				}
			};
			// positions to ask Filippo about (teach.h), from a share of the normal games
			TeachRecorder teach;
			if(queue_out && !gpc.start && std::uniform_real_distribution<double>(0, 1)(rng) < queue_share)
				gpc2.teach = &teach;
			Game g = play_game(db, scripts, d0, d1, gseed, gpc2, b0, b1, record, hook, &current);
			written += write_positions(out, pos, g, gid, src);
			if(queue_out && !g.teach.empty()) {
				const std::string names[2] = {d0.name, d1.name};
				const int arch[2] = {static_cast<int>(archetype_key(db, d0)), static_cast<int>(archetype_key(db, d1))};
				*queue_out << teach_game_line(gid, g.full_replay, names, arch, g.teach) << "\n";
				queue_out->flush();
				queued += static_cast<int>(g.teach.size());
			}
			if(ne_out) {
				for(const auto& c : chances) {
					*ne_out << "{\"g\":" << json::quote(gid) << ",\"z\":" << (c.player == 0 ? g.z0 : 1.0 - g.z0) << ",\"u\":" << (c.used ? 1 : 0)
					        << ",\"f\":[";
					for(size_t i = 0; i < c.f.size(); ++i)
						*ne_out << (i ? "," : "") << c.f[i];
					*ne_out << "]}\n";
				}
				ne_out->flush();
			}
			if(games_out && !gpc.start) {
				// which non-engine cards each side had early, for their values (tools/ml/nonengine.py)
				*games_out << "{\"g\":" << json::quote(gid) << ",\"z0\":" << g.z0 << ",\"fin\":" << (g.finished ? 1 : 0) << ",\"arch\":["
				           << archetype_key(db, d0) << "," << archetype_key(db, d1) << "],\"ne\":[";
				for(int p = 0; p < 2; ++p) {
					*games_out << (p ? "," : "") << "[";
					bool f = true;
					for(const auto& c : nonengine(p ? d1 : d0)) {
						if(c.engine() || !c.copies)
							continue;
						const uint32_t sid = db.script_id(c.code);
						*games_out << (f ? "" : ",") << "{\"c\":" << sid << ",\"n\":" << c.copies << ",\"seen\":" << (seen[p].count(sid) ? 1 : 0)
						           << "}";
						f = false;
					}
					*games_out << "]";
				}
				*games_out << "]";
				if(!g.finished) {
					// a game cut (turn limit, time, moves): why, where it stood, what took the time and its last
					// moves (tools/ml/turn_cap.py)
					char secs[32];
					std::snprintf(secs, sizeof secs, "%.0f", g.seconds);
					*games_out << ",\"why\":" << json::quote(g.why) << ",\"secs\":" << secs << ",\"moves\":" << g.moves << ",\"spent\":[";
					for(size_t i = 0; i < g.spent.size(); ++i) {
						std::snprintf(secs, sizeof secs, "%.0f", g.spent[i].seconds);
						*games_out << (i ? "," : "") << "[" << json::quote(g.spent[i].what) << "," << g.spent[i].n << "," << secs << "]";
					}
					*games_out << "]";
					*games_out << ",\"turns\":" << g.turns << ",\"lp\":[" << g.lp[0] << "," << g.lp[1] << "],\"last\":[";
					const size_t from = g.last_moves.size() > static_cast<size_t>(kCutMoves) ? g.last_moves.size() - kCutMoves : 0;
					for(size_t i = from; i < g.last_moves.size(); ++i)
						*games_out << (i > from ? "," : "") << json::quote(g.last_moves[i]);
					*games_out << "]";
				}
				*games_out << "}\n";
				games_out->flush();
			}
			const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
			std::printf("game %s: %s, %d turns, winner %d (z %.2f, LP %d/%d), %zu positions, %.0fs\n", gid.c_str(),
			            g.finished ? "finished" : "cut", g.turns, g.winner, g.z0, g.lp[0], g.lp[1], pos.size(), secs);
			std::fflush(stdout);
			return g;
		};

		if(!starts.empty() && unit(rng) < start_share) {
			// a real game's position, played on by the bots (with that game's decks)
			const Start& st = starts[rng() % starts.size()];
			Scenario sc = st.sc;
			PlayConfig spc = pc;
			spc.turn_offset = st.turn - 1;
			sc.seed = rng();
			spc.start = &sc;
			Bot b{net, policy, nullptr, timing};
			one(sc.decks[0], sc.decks[1], b, b, sc.seed, spc, match_id, "start");
			continue;
		}
		if(!board_starts.empty() && unit(rng) < board_share) {
			// a real end board: the format deck that left it goes first, any format deck second
			const BoardStart& bs = board_starts[rng() % board_starts.size()];
			const size_t second = rng() % decks.size();
			Scenario sc = bs.sc;
			sc.decks[0] = decks[second];
			sc.decks[1] = decks[bs.first];
			for(int p = 0; p < 2; ++p) {
				sc.hand[p].clear();
				sc.hand_known[p] = false;
			}
			sc.seed = rng();
			PlayConfig spc = pc;
			spc.turn_offset = 1;
			spc.start = &sc;
			one(sc.decks[0], sc.decks[1], Bot{net, policy, dk.guides[second], timing}, Bot{net, policy, dk.guides[bs.first], timing},
			    sc.seed, spc, match_id, "board");
			continue;
		}
		const size_t a = rng() % decks.size(), bdx = rng() % decks.size();
		const size_t idx[2] = {a, bdx};
		if(!bo3) {
			const bool swap = gi % 2 == 1;
			const size_t p0 = swap ? bdx : a, p1 = swap ? a : bdx;
			one(decks[p0], decks[p1], Bot{net, policy, dk.guides[p0], timing}, Bot{net, policy, dk.guides[p1], timing},
			    seed * 7919 + static_cast<uint64_t>(gi), pc, match_id, nullptr);
			continue;
		}
		// a match: game 1 by a coin flip, then the loser chooses to go first or second; games 2-3 sided
		int wins[2] = {0, 0};
		int first = static_cast<int>(rng() % 2);  // index into idx: who goes first
		for(int game = 1; game <= 3 && wins[0] < 2 && wins[1] < 2; ++game) {
			const size_t f = idx[first], s = idx[1 - first];
			const Deck& df = game == 1 ? decks[f] : siding.sided(f, s, true, decks);
			const Deck& ds = game == 1 ? decks[s] : siding.sided(s, f, false, decks);
			Game g = one(df, ds, Bot{net, policy, dk.guides[f], timing}, Bot{net, policy, dk.guides[s], timing},
			             seed * 7919 + static_cast<uint64_t>(gi) * 3 + static_cast<uint64_t>(game), pc,
			             match_id + "-g" + std::to_string(game), nullptr);
			int loser;
			if(g.winner == 0) {
				++wins[first];
				loser = 1 - first;
			} else if(g.winner == 1) {
				++wins[1 - first];
				loser = first;
			} else {
				loser = static_cast<int>(rng() % 2);
			}
			if(wins[0] >= 2 || wins[1] >= 2)
				break;
			double edge = 0;
			bool goes_first = choose_first(db, decks[idx[loser]], decks[idx[1 - loser]], &edge);
			const bool turned = unit(rng) < choice_explore;
			if(turned)
				goes_first = !goes_first;
			std::printf("match %s: the loser (deck %zu) goes %s (first minus second %+.2f%s)\n", match_id.c_str(), idx[loser],
			            goes_first ? "first" : "second", edge, turned ? ", turned around" : "");
			first = goes_first ? loser : 1 - loser;
		}
	}
	std::printf("%d positions written", written);
	if(pol_out)
		std::printf(", %d policy examples", examples);
	if(queue_out)
		std::printf(", %d positions to ask about", queued);
	std::printf("\n");
	return 0;
}

int run_arena(const std::vector<std::string>& decks_paths, const CardDB& db, ScriptCache& scripts, const Opts& opt) {
	auto get = [&](const std::string& k, const std::string& def) { return opt_get(opt, k, def); };
	std::string err;
	Decks dk;
	if(!load_decks(decks_paths, db, opt, dk))
		return 1;
	const auto& decks = dk.decks;
	auto fresh = net_from(get("net", "none"), db, err);
	if(!err.empty()) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	auto old = net_from(get("vs", "none"), db, err);
	if(!err.empty()) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	const std::string phone = get("phone-policy", "");
	auto fresh_pol = policy_from(get("policy", ""), phone, db);
	auto old_pol = policy_from(get("vs-policy", ""), phone, db);
	auto fresh_t = timing_from(get("ne-timing", ""), db);
	auto old_t = timing_from(get("vs-ne-timing", ""), db);
	// --params / --vs-params: evaluator settings (eval_params.h), unset: the card database's
	const bool params_set = opt.count("params") || opt.count("vs-params");
	auto fresh_p = params_from(get("params", ""));
	auto old_p = params_from(get("vs-params", ""));
	const int games = std::stoi(get("games", "8"));
	PlayConfig pc;
	pc.max_seconds = 900;  // a game the bots keep repeating something in is cut, not waited for
	pc.iterations = std::stoi(get("iterations", "300"));
	pc.max_turns = std::stoi(get("turns", "14"));
	ci_watchdog(pc);
	const uint64_t seed = std::stoull(get("seed", "1"));
	double points = 0;
	int played = 0;
	std::vector<double> pairs;
	double pair_points = 0;
	for(int gi = 0; gi < games; ++gi) {
		// deck pairs in turn (each --seed starts further along, so parallel arenas cover different
		// pairs); the new bot sits first, then second, with the same decks and shuffles
		const size_t pair = static_cast<size_t>(gi / 2) + static_cast<size_t>((seed - 1) * static_cast<uint64_t>((games + 1) / 2));
		const size_t ia = pair % decks.size();
		const size_t ib = (pair / decks.size() + 1 + pair) % decks.size();
		const bool new_first = gi % 2 == 0;
		const Bot nb0{fresh, fresh_pol, dk.guides[ia], fresh_t, fresh_p, params_set}, ob0{old, old_pol, dk.guides[ia], old_t, old_p, params_set};
		const Bot nb1{fresh, fresh_pol, dk.guides[ib], fresh_t, fresh_p, params_set}, ob1{old, old_pol, dk.guides[ib], old_t, old_p, params_set};
		Game g = play_game(db, scripts, decks[ia], decks[ib], seed * 104729 + static_cast<uint64_t>(pair), pc, new_first ? nb0 : ob0,
		              new_first ? ob1 : nb1, [](LiveDuel&) {});
		const double r = new_first ? g.z0 : 1.0 - g.z0;
		points += r;
		pair_points += r;
		++played;
		if(gi % 2 == 1 || gi + 1 == games) {
			pairs.push_back(pair_points / (gi % 2 == 1 ? 2 : 1));
			pair_points = 0;
		}
		std::printf("game %d/%d: new bot %s, %s %d turns -> %.2f (total %.2f/%d)\n", gi + 1, games, new_first ? "first" : "second",
		            g.finished ? "finished" : "cut", g.turns, r, points, played);
		std::fflush(stdout);
	}
	const double share = played ? points / played : 0.5;
	std::printf("new bot score: %.3f over %d games\n", share, played);
	if(opt.count("out")) {
		std::ofstream o(get("out", ""));
		o << "{\"score\":" << share << ",\"games\":" << played << ",\"pairs\":[";
		for(size_t i = 0; i < pairs.size(); ++i)
			o << (i ? "," : "") << pairs[i];
		o << "]}\n";
	}
	return 0;
}

int run_library(const std::string& deck_path, const CardDB& db, ScriptCache& scripts, const Opts& opt) {
	auto get = [&](const std::string& k, const std::string& def) { return opt_get(opt, k, def); };
	Deck d;
	std::string err;
	if(!load_ydk(deck_path, d, &err)) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	const int hands = std::stoi(get("hands", "40"));
	const int iterations = std::stoi(get("iterations", "1500"));
	auto t0 = std::chrono::steady_clock::now();
	// --boards starts.jsonl: real end boards (real games at the start of turn 2) to go second against
	std::vector<Scenario> boards;
	if(opt.count("boards"))
		boards = load_end_boards(opt.at("boards"));
	if(!boards.empty())
		std::printf("%zu real end boards to go second against (%s of the hands)\n", boards.size(), get("second-share", "0.4").c_str());
	auto res = build_reference(db, scripts, d, hands, iterations, std::stoull(get("seed", "1")), nullptr, [&](int done, int total) {
		const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		std::printf("hand %d/%d, %.0fs\n", done, total, secs);
		std::fflush(stdout);
	}, nullptr, boards.empty() ? nullptr : &boards, std::stod(get("second-share", "0.4")));
	{
		int second = 0, wins = 0;
		for(const auto& lp : res.library) {
			second += lp.piece.second ? 1 : 0;
			wins += lp.piece.second && lp.best >= 10 ? 1 : 0;
		}
		std::printf("%d of the %zu pieces found going second (%d of them in a line that won)\n", second, res.library.size(), wins);
	}
	std::vector<LibraryPiece> lib = res.library;
	const int run_lines = static_cast<int>(res.samples.size());
	// --new-out: this run's own pieces, for the format's shared pool (ygoe-cli pool-merge)
	if(opt.count("new-out"))
		std::ofstream(opt.at("new-out")) << "{\"lines\":" << run_lines << ",\"pieces\":" << library_json(db, res.library, run_lines) << "}";
	// --pool: the pieces the earlier runs of every deck found (the shared pool): all those this
	// deck can play, whichever deck or archetype found them (an Elfnote deck's Power Patron
	// lines reach the Power Patron decks, a hybrid gets the lines of each of its engines)
	size_t pooled = 0;
	if(opt.count("pool") && std::ifstream(opt.at("pool")).good()) {
		const json::Value v = json::Value::parse(read_file(opt.at("pool")));
		auto earlier = playable_by(db, d, parse_library(db, v.is_object() ? v["pieces"] : v));
		pooled = earlier.size();
		merge_library(lib, earlier);
	}
	sort_library(lib, static_cast<size_t>(std::stoi(get("max-pieces", "2000"))));
	const size_t own = lib.size();
	if(opt.count("pieces")) {
		auto more = playable_by(db, d, parse_library(db, read_file(opt.at("pieces"))));
		lib.insert(lib.end(), more.begin(), more.end());
	}
	std::ofstream(get("out", base_name(deck_path) + ".json")) << library_json(db, lib, static_cast<int>(res.samples.size()));
	std::printf("%zu pieces: from %d lines this run and %zu the shared pool has that it can play; %zu from the app's replays and videos\n",
	            own, run_lines, pooled, lib.size() - own);
	return 0;
}

// ygoe-cli pool-merge <pool.json> <new.json> [...] --out pool.json [--decks <dir>] [--max 50000]
//                   [--days 21] [--app-out app_pool.json --app-per-deck 1500]: the format's shared
// pool of combo pieces, with the pieces the decks found in this run (library --new-out) added.
// What goes: a piece another beats in everything (drop_dominated), and one no format deck
// (--decks) can play that no run has found for --days days. --max is only a ceiling for a
// broken run; past it each format deck keeps an even share of what it can play.
// --app-out: the app's copy (its computer's bots and Deepen read it whole): the best
// --app-per-deck pieces of each format deck.
int run_pool_merge(const std::vector<std::string>& files, const CardDB& db, const Opts& opt) {
	std::vector<LibraryPiece> pool;
	long lines = 0;
	size_t added = 0;
	const int today = static_cast<int>(std::chrono::duration_cast<std::chrono::hours>(
	                                      std::chrono::system_clock::now().time_since_epoch()).count() / 24);
	for(size_t i = 0; i < files.size(); ++i) {
		if(!std::ifstream(files[i]).good())
			continue;  // no pool yet
		const json::Value v = json::Value::parse(read_file(files[i]));
		auto more = parse_library(db, v.is_object() ? v["pieces"] : v);
		if(v.is_object())
			lines += v["lines"].integer(0);
		for(auto& m : more)
			if(i > 0 || !m.seen)  // found in this run (and the pool's from before days were kept: today)
				m.seen = today;
		if(i > 0)
			added += more.size();
		merge_library(pool, more);
	}
	const size_t merged = pool.size();
	const size_t dominated = drop_dominated(pool);
	sort_library(pool, SIZE_MAX);
	// the format's decks: which pieces each can play
	std::vector<std::vector<uint32_t>> cards;
	if(opt.count("decks"))
		for(const auto& e : std::filesystem::directory_iterator(opt.at("decks")))
			if(e.path().extension() == ".ydk") {
				Deck d;
				if(!load_ydk(e.path().string(), d))
					continue;
				std::vector<uint32_t> c;
				for(auto* l : {&d.main, &d.extra})
					for(auto x : *l)
						c.push_back(db.script_id(x));
				std::sort(c.begin(), c.end());
				cards.push_back(std::move(c));
			}
	auto plays = [&](size_t i, const LibraryPiece& p) {
		if(p.piece.needs_hand.empty())
			return false;
		for(auto c : p.piece.needs_hand)
			if(!std::binary_search(cards[i].begin(), cards[i].end(), db.script_id(c)))
				return false;
		return true;
	};
	std::vector<std::vector<size_t>> of(cards.size());
	std::vector<char> any(pool.size(), 0);
	for(size_t j = 0; j < pool.size(); ++j)
		for(size_t i = 0; i < cards.size(); ++i)
			if(plays(i, pool[j])) {
				of[i].push_back(j);
				any[j] = 1;
			}
	// the best `share` of each deck's pieces (a third of them its going-second ones) marked in `keep`
	auto take = [&](size_t share, std::vector<char>& keep) {
		size_t kept = 0;
		for(size_t i = 0; i < cards.size(); ++i) {
			size_t mine = 0, second = 0;
			for(size_t j : of[i])
				if(pool[j].piece.second && second < share / 3) {
					++second;
					++mine;
					kept += keep[j] ? 0 : 1;
					keep[j] = 1;
				}
			for(size_t j : of[i])
				if(mine < share && !(pool[j].piece.second && keep[j])) {
					++mine;
					kept += keep[j] ? 0 : 1;
					keep[j] = 1;
				}
		}
		return kept;
	};
	size_t aged = 0;
	const int days = std::stoi(opt_get(opt, "days", "21"));
	const size_t cap = static_cast<size_t>(std::stoi(opt_get(opt, "max", "50000")));
	{
		std::vector<char> keep(pool.size(), 1);
		if(!cards.empty())
			for(size_t j = 0; j < pool.size(); ++j)
				if(!any[j] && pool[j].seen && pool[j].seen < today - days) {
					keep[j] = 0;
					++aged;
				}
		size_t left = 0;
		for(char k : keep)
			left += k ? 1 : 0;
		if(left > cap) {  // the ceiling: an even share per deck first, then the rest in order
			std::vector<char> k2(pool.size(), 0);
			size_t kept = cards.empty() ? 0 : take(cap / cards.size(), k2);
			for(int pass = 0; pass < 2; ++pass)
				for(size_t j = 0; j < pool.size() && kept < cap; ++j)
					if(keep[j] && !k2[j] && (pass == 1 || any[j])) {
						k2[j] = 1;
						++kept;
					}
			keep = std::move(k2);
		}
		if(opt.count("app-out")) {
			std::vector<char> app(pool.size(), 0);
			if(!cards.empty())
				take(static_cast<size_t>(std::stoi(opt_get(opt, "app-per-deck", "1500"))), app);
			std::vector<LibraryPiece> out;
			for(size_t j = 0; j < pool.size(); ++j)
				if(app[j] && keep[j])
					out.push_back(pool[j]);
			if(cards.empty())  // no decks: the first ones
				out.assign(pool.begin(), pool.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(pool.size(), 8000)));
			std::ofstream(opt.at("app-out")) << "{\"lines\":" << lines << ",\"pieces\":" << library_json(db, out, static_cast<int>(lines)) << "}";
			std::printf("the app's copy: %zu pieces\n", out.size());
		}
		std::vector<LibraryPiece> out;
		for(size_t j = 0; j < pool.size(); ++j)
			if(keep[j])
				out.push_back(std::move(pool[j]));
		pool = std::move(out);
	}
	std::ofstream(opt_get(opt, "out", "pool.json")) << "{\"lines\":" << lines << ",\"pieces\":" << library_json(db, pool, static_cast<int>(lines)) << "}";
	std::printf("shared pool: %zu pieces from %ld lines (%zu pieces found this run; %zu merged, %zu beaten in everything by another, "
	            "%zu no format deck plays for %d days)\n",
	            pool.size(), lines, added, merged, dominated, aged, days);
	return 0;
}

int run_policy_train(const std::vector<std::string>& files, const CardDB& db, const Opts& opt) {
	auto get = [&](const std::string& k, const std::string& def) { return opt_get(opt, k, def); };
	// how much a real player's move counts against a bot search's (their files carry kHumanScale):
	// at 2, 37,000 of them pulled the policy away from the searches (2 Dec: searches' log loss
	// 1.077 -> 1.089); 0.5 counts each one like a search's example
	const float human_scale = std::stof(get("human-scale", "0.5"));
	std::vector<PolicyExample> train, val;
	std::vector<char> val_human;  // per held-out example: a real player's move (human.h)
	std::hash<std::string> h;
	for(const auto& path : files) {
		std::ifstream in(path);
		std::string line;
		while(std::getline(in, line)) {
			auto v = json::Value::parse(line);
			if(!v.is_object())
				continue;  // a line cut by a stopped job
			PolicyExample e;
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
				continue;
			e.chosen = static_cast<int>(std::max_element(e.target.begin(), e.target.end()) - e.target.begin());
			e.weight = static_cast<float>(v["w"].num(1));
			if(v["kind"].str() == "hex")
				e.weight *= human_scale;  // real players' moves: written at kHumanScale (2), counted once
			if(!(e.weight > 0))
				continue;
			if(h(v["g"].str()) % 100 < 15) {
				val.push_back(std::move(e));
				val_human.push_back(v["kind"].str() == "hex");
			} else {
				train.push_back(std::move(e));
			}
		}
	}
	if(val.empty())  // few games: every 7th example instead
		for(size_t i = train.size(); i-- > 0;)
			if(i % 7 == 3) {
				val.push_back(std::move(train[i]));
				val_human.push_back(0);
				train.erase(train.begin() + static_cast<long>(i));
			}
	// the held-out real players' moves and the bots' searches apart: what's learned from one
	// mustn't make the other worse
	std::vector<PolicyExample> val_h, val_s;
	for(size_t i = 0; i < val.size(); ++i)
		(val_human[i] ? val_h : val_s).push_back(val[i]);
	if(train.empty() || val.empty()) {
		std::fprintf(stderr, "not enough policy examples (%zu training, %zu held out)\n", train.size(), val.size());
		return 1;
	}
	Policy rules(db);
	Policy p(db);
	if(opt.count("init"))
		p.from_json(read_file(opt.at("init")));
	const double rule_loss = rules.loss_of(val), before = p.loss_of(val);
	const double h_before = p.loss_of(val_h), s_before = p.loss_of(val_s);
	auto tl = p.train(train, std::stoi(get("epochs", "4")), std::stod(get("rate", "0.05")));
	const double after = p.loss_of(val);
	std::ofstream(get("out", "policy.json")) << p.to_json();
	std::ostringstream r;
	r << "{\"examples\":" << train.size() << ",\"validation_examples\":" << val.size() << ",\"rules_logloss\":" << rule_loss
	  << ",\"init_logloss\":" << before << ",\"policy_logloss\":" << after << ",\"train_logloss_before\":" << tl.first
	  << ",\"train_logloss_after\":" << tl.second << ",\"human_validation_examples\":" << val_h.size()
	  << ",\"human_init_logloss\":" << h_before << ",\"human_policy_logloss\":" << p.loss_of(val_h)
	  << ",\"selfplay_init_logloss\":" << s_before << ",\"selfplay_policy_logloss\":" << p.loss_of(val_s) << "}";
	std::printf("%s\n", r.str().c_str());
	if(opt.count("report"))
		std::ofstream(opt.at("report")) << r.str() << "\n";
	return 0;
}

// ygoe-cli nonengine <deck.ydk> [<opponent.ydk> ...]: the deck's non-engine cards (Main and Side
// Deck) with their role, what they stop and their measured value against the opponents (the
// format when none are given: data/nonengine_values.json), best first.
int run_nonengine(const std::vector<std::string>& paths, const CardDB& db) {
	std::vector<Deck> decks;
	for(const auto& p : paths) {
		Deck d;
		std::string err;
		if(!load_ydk(p, d, &err)) {
			std::fprintf(stderr, "%s\n", err.c_str());
			return 1;
		}
		decks.push_back(std::move(d));
	}
	const Deck& mine = decks.front();
	std::vector<Deck> opp(decks.begin() + 1, decks.end());
	std::printf("archetype %u; measured values: %s\n", archetype_key(db, mine), db.nonengine_values() ? "yes" : "none yet");
	std::printf("%-44s %-14s %5s %5s %8s %8s %6s  stops\n", "card", "role", "main", "side", "1st", "2nd", "games");
	for(const auto& ch : rank_nonengine(db, mine, opp)) {
		std::string stops;
		for(const auto& s : stops_names(ch.card.stops))
			stops += (stops.empty() ? "" : ", ") + s;
		auto pct = [&](double v, bool m) {
			char b[16];
			std::snprintf(b, sizeof b, m ? "%+.1f%%" : "-", v * 100);
			return std::string(b);
		};
		std::printf("%-44.44s %-14s %5d %5d %8s %8s %6d  %s\n", db.name(db.script_id(ch.card.code)).c_str(), ne_role_name(ch.card.role),
		            ch.card.copies, ch.card.side_copies, pct(ch.value_first, ch.measured_first).c_str(), pct(ch.value_second, ch.measured_second).c_str(), ch.games, stops.c_str());
	}
	return 0;
}

// ygoe-cli netcheck net.json positions.jsonl: the network's correction for each position (to
// compare with tools/ml, which must compute the same).
int run_netcheck(const std::string& net_path, const std::string& positions) {
	ValueNet net;
	std::string err;
	if(!net.load_file(net_path, &err)) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	std::ifstream in(positions);
	std::string line;
	while(std::getline(in, line)) {
		auto v = json::Value::parse(line);
		std::vector<float> f;
		for(size_t i = 0; i < v["f"].size(); ++i)
			f.push_back(static_cast<float>(v["f"][i].num(0)));
		std::vector<uint32_t> c;
		for(size_t i = 0; i < v["c"].size(); ++i)
			c.push_back(static_cast<uint32_t>(v["c"][i].integer(0)));
		std::printf("%.6f\n", net.correction(f, c));
	}
	return 0;
}


// ygoe-cli teach answers|check|show (teach.h):
//   answers <queue.json> <answers.jsonl>... [--examples F] [--positions F] [--value-iterations 600]
//   check <queue.json> <answers.jsonl>... [--net F] [--policy F] [--vs-net F --vs-policy F]
//         [--iterations 200] [--max 150] [--held-out] [--out F]: how many answered positions each bot gets right
//   show <queue.json> <id>: the item's position rebuilt, and its answers
int run_teach(const std::vector<std::string>& args, const CardDB& db, ScriptCache& scripts, const Opts& opt) {
	auto get = [&](const std::string& k, const std::string& def) { return opt_get(opt, k, def); };
	if(args.size() < 2) {
		std::fprintf(stderr, "usage: ygoe-cli teach answers|check|show <queue.json> ...\n");
		return 2;
	}
	std::string err;
	const json::Value queue = json::Value::parse(read_file(args[1]), &err);
	if(!queue.is_object()) {
		std::fprintf(stderr, "%s: %s\n", args[1].c_str(), err.empty() ? "not a queue" : err.c_str());
		return 1;
	}
	std::vector<json::Value> answers;
	for(size_t i = 2; i < args.size(); ++i) {
		std::ifstream f(args[i]);
		std::string line;
		while(std::getline(f, line))
			if(!line.empty())
				answers.push_back(json::Value::parse(line));
	}
	if(args[0] == "answers") {
		std::unique_ptr<std::ofstream> ex, pos;
		if(opt.count("examples"))
			ex = std::make_unique<std::ofstream>(opt.at("examples"), std::ios::app);
		if(opt.count("positions"))
			pos = std::make_unique<std::ofstream>(opt.at("positions"), std::ios::app);
		const TeachAnswerStats st = teach_answers(db, scripts, queue, answers, ex.get(), pos.get(), std::stoi(get("value-iterations", "600")));
		for(const auto& e : st.errors)
			std::printf("  %s\n", e.c_str());
		std::printf("Filippo's answers: %d (%d skipped or not rebuilt), %d policy examples, %d value positions\n", st.answers, st.skipped,
		            st.examples, st.positions);
		return 0;
	}
	if(args[0] == "check") {
		const int iterations = std::stoi(get("iterations", "200")), max = std::stoi(get("max", "150"));
		const bool held = opt.count("held-out") > 0;
		auto run = [&](const std::string& net, const std::string& pol, const char* name) {
			std::string e;
			auto n = net_from(net, db, e);
			auto p = policy_from(pol, "", db);
			const TeachCheck tc = teach_check(db, scripts, queue, answers, n, p, iterations, max, held);
			std::printf("%s bot: %d of %d answered positions picked as Filippo did (held-out fifth: %d of %d)\n", name, tc.matched, tc.checked,
			            tc.held_out_matched, tc.held_out);
			std::ostringstream o;
			o << "{\"checked\":" << tc.checked << ",\"matched\":" << tc.matched << ",\"held_out\":" << tc.held_out
			  << ",\"held_out_matched\":" << tc.held_out_matched << "}";
			return o.str();
		};
		std::string out = "{\"new\":" + run(get("net", ""), get("policy", ""), "new");
		if(opt.count("vs-net") || opt.count("vs-policy"))
			out += ",\"old\":" + run(get("vs-net", ""), get("vs-policy", ""), "current");
		out += "}";
		if(opt.count("out"))
			std::ofstream(opt.at("out")) << out << "\n";
		std::printf("%s\n", out.c_str());
		return 0;
	}
	if(args[0] == "show" && args.size() >= 3) {
		const std::string id = args[2];
		for(const auto& it : queue["items"].items()) {
			if(it["id"].str() != id)
				continue;
			const json::Value& r = queue["games"][it["g"].str()];
			DuelSetup setup;
			std::vector<ReplayStep> steps;
			if(!setup_from_json(r["setup"], setup, &err) || !replay_steps_from_json(r["responses"], steps, &err)) {
				std::fprintf(stderr, "%s\n", err.c_str());
				return 1;
			}
			LiveDuel live(db, scripts, setup, steps, static_cast<size_t>(it["to"].integer(0)));
			if(!live.ok()) {
				std::fprintf(stderr, "%s\n", live.error().c_str());
				return 1;
			}
			const Decision& d = live.duel().decision();
			std::printf("%s: turn %u, P%d %s\n", id.c_str(), live.duel().turn(), int(d.player), decision_name(d.type));
			for(const auto& o : d.options)
				std::printf("  %s%s\n", o.label.c_str(), o.label == it["pick"].str() ? "   <- engine" : "");
			return 0;
		}
		std::fprintf(stderr, "no item %s\n", id.c_str());
		return 1;
	}
	std::fprintf(stderr, "usage: ygoe-cli teach answers|check|show <queue.json> ...\n");
	return 2;
}

}  // namespace ygoe
