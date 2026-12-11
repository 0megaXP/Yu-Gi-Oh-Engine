// Command-line front end for the engine.
//
//   ygoe-cli analyze <state.txt> [options]     best plays + end boards for a position
//   ygoe-cli profile <deck.ydk>                what a deck relies on, its interruptions
//   ygoe-cli side <mine.ydk> <theirs.ydk>      side-deck plan, going first and second
//   ygoe-cli proxy <deck.ydk> [count]          sample opening hands
//
// Common options: --data DIR (default ./data)  --scripts DIR (default ./third_party/CardScripts)
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <algorithm>
#ifdef __unix__
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <atomic>
#include <thread>
#include <map>
#include <set>
#include <random>
#include <sstream>
#include <string>

#include "analyze.h"
#include "book.h"
#include "evaluate.h"
#include "json.h"
#include "api.h"
#include "follow.h"
#include "human.h"
#include "reach.h"
#include "trigger.h"
#include "live.h"
#include "nettrain.h"
#include "deck.h"
#include "ocgapi_constants.h"
#include "profile.h"
#include "side.h"
#include "pieces.h"
#include "reference.h"
#include "policy.h"
#include "search.h"

using namespace ygoe;

namespace ygoe {
int run_unit(const CardDB& db);
}
namespace ygoe {
int run_bench(const std::string& suite, const std::string& data, const std::string& scripts,
              const std::map<std::string, std::string>& opt);
int run_selfplay(const std::vector<std::string>& decks, const CardDB& db, ScriptCache& scripts,
                 const std::map<std::string, std::string>& opt);
int run_arena(const std::vector<std::string>& decks, const CardDB& db, ScriptCache& scripts,
              const std::map<std::string, std::string>& opt);
int run_netcheck(const std::string& net, const std::string& positions);
int run_library(const std::string& deck, const CardDB& db, ScriptCache& scripts, const std::map<std::string, std::string>& opt);
int run_pool_merge(const std::vector<std::string>& files, const CardDB& db, const std::map<std::string, std::string>& opt);
int run_policy_train(const std::vector<std::string>& files, const CardDB& db, const std::map<std::string, std::string>& opt);
int run_nonengine(const std::vector<std::string>& decks, const CardDB& db);
}

namespace {

struct Args {
	std::vector<std::string> pos;
	std::map<std::string, std::string> opt;
	std::string get(const std::string& k, const std::string& def = "") const {
		auto it = opt.find(k);
		return it == opt.end() ? def : it->second;
	}
	bool has(const std::string& k) const { return opt.count(k) > 0; }
};

Args parse(int argc, char** argv) {
	Args a;
	for(int i = 1; i < argc; ++i) {
		std::string s = argv[i];
		if(s.rfind("--", 0) == 0) {
			std::string key = s.substr(2);
			if(i + 1 < argc && std::strncmp(argv[i + 1], "--", 2) != 0 &&
			   key != "no-verify" && key != "json" && key != "quiet")
				a.opt[key] = argv[++i];
			else
				a.opt[key] = "1";
		} else {
			a.pos.push_back(s);
		}
	}
	return a;
}

int usage() {
	std::fprintf(stderr,
	             "usage:\n"
	             "  ygoe-cli analyze <state.txt> [--iterations N] [--seconds S] [--threads T] [--samples D] [--library lib.json] [--openers S]\n"
	             "                   [--lines K] [--verify-iterations N] [--no-verify] [--json] [--out FILE]\n"
	             "  ygoe-cli openers <state.txt> [--library lib.json] [--top 4] [--only a,b] [--repeat 4] [--plan-seconds 8] [--lines]\n"
	             "                   (how steadily the line after each way to start the turn is found)\n"
	             "  ygoe-cli book-keys <deck.ydk> [--top 30] [--book book.json]   (the opening hands' keys, in build order)\n"
	             "  ygoe-cli book <deck.ydk> [--book old.json] [--out book.json] [--minutes 90] [--per-key 120] [--builds 3] [--library lib.json] [--only a,b]\n"
	             "                   (the opening book: the best going-first lines per hand, book.h)\n"
	             "  ygoe-cli profile <deck.ydk>\n"
	             "  ygoe-cli side <mine.ydk> <theirs.ydk> [--simulate N] [--iterations N]\n"
	             "  ygoe-cli proxy <deck.ydk> [count]\n"
	             "  ygoe-cli json <analyze|profile|side> <request.json>   (the app API, see docs/api.md)\n"
	             "  ygoe-cli bench <suite.json> [--out result.json] [--baseline old.json] [--only lines,interrupts,hands,duels]\n"
	             "  ygoe-cli selfplay <a.ydk> [b.ydk ...] --games N --out positions.jsonl [--seed S --iterations 300 --turns 14 --net f|none]\n"
	             "  ygoe-cli arena <a.ydk> [b.ydk ...] --games N --net new.json [--vs old.json|none] [--policy p.json --vs-policy q.json] [--out result.json]\n"
	             "  ygoe-cli nonengine <deck.ydk> [opponent.ydk ...]   (non-engine cards: role, measured value)\n"
	             "  ygoe-cli library <deck.ydk> --out lib.json [--hands 40 --iterations 1500 --pieces app_pieces.json]\n"
	             "                   [--pool pool.json --new-out new.json]   (the format's shared pool of pieces)\n"
	             "  ygoe-cli pool-merge <pool.json> <new.json> [...] --out pool.json [--max 5000]\n"
	             "  ygoe-cli policy-train <examples.jsonl> [...] --out policy.json [--init policy.json --epochs 4 --report r.json]\n"
	             "  ygoe-cli bridges <deck.ydk> [--reach data/reach.tsv]   (cards taking the deck into another archetype)\n"
	             "  ygoe-cli reachscan <a.ydk> [b.ydk ...] [--shard I/N] [--out reach.tsv]\n"
	             "  ygoe-cli triggers <deck.ydk | passcode ...>   (each card's triggers, classified)\n"
	             "  ygoe-cli duel <deck0.ydk> <deck1.ydk> [--bot0 easy|normal|strong] [--bot1 ...] [--turns N] [--seed S] [--save replay.json]\n"
	             "                [--lib0 lib.json --lib1 lib.json] [--book0 book.json --book1 book.json] [--policy policy.json] [--name0 N --name1 N]   (--save: the app's duel replay)\n"
	             "  ygoe-cli learn <deck.ydk> [opponent.ydk ...] --dir DIR [--minutes 10] [--iterations 200] [--turns 12]\n"
	             "  ygoe-cli train-net <positions.jsonl> [...] --out value_net.json [--init net.json] [--epochs 60]\n"
	             "  ygoe-cli simreplay <replay.json> [--at N]   (a duel saved from the app's simulator)\n"
	             "  ygoe-cli boardreplay <end_boards.jsonl> --out replay.json [--line N]   (an end board to play turn 2 from)\n"
	             "  ygoe-cli followall <inputs.jsonl> --out positions.jsonl --summary follows.jsonl [--shard i/n]\n"
	             "                   (follows the app's uploaded games: one follow request per line)\n"
	             "  ygoe-cli sims <sims.jsonl> [--starts starts.jsonl] [--examples hex.jsonl] [--example-budget S]\n"
	             "                   (the app's simulator duels: start positions, the human's moves judged)\n"
	             "options: --data DIR  --scripts DIR\n");
	return 2;
}

// A .ydk as the API's deck object ({"main":[...],"extra":[...],"side":[...]}); "{}" if unreadable.
std::string ydk_json(const std::string& path) {
	Deck d;
	std::string err;
	if(!load_ydk(path, d, &err))
		return "{}";
	auto list = [](const std::vector<uint32_t>& v) {
		std::string s = "[";
		for(size_t i = 0; i < v.size(); ++i)
			s += (i ? "," : "") + std::to_string(v[i]);
		return s + "]";
	};
	return "{\"main\":" + list(d.main) + ",\"extra\":" + list(d.extra) + ",\"side\":" + list(d.side) + "}";
}

std::string pct(double v) { return std::to_string(static_cast<int>(v * 100 + 0.5)) + "%"; }

int cmd_profile(const CardDB& db, const Args& a) {
	if(a.pos.size() < 2)
		return usage();
	Deck d;
	std::string err;
	if(!load_ydk(a.pos[1], d, &err)) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	auto p = profile_deck(db, d);
	auto sets = dominant_setcodes(db, d);
	std::printf("%s\n  %s\n  engine cards in Main Deck: %d\n  key engine cards:\n", d.name.c_str(), p.summary().c_str(),
	            p.engine_cards);
	for(auto& [code, w] : p.key_cards)
		std::printf("    %s\n", db.name(db.script_id(code)).c_str());
	std::printf("  interruptions in the 40 (value vs a generic deck):\n");
	DeckProfile generic;
	generic.monster_effects = 0.5;
	generic.hand_effects = 0.15;
	generic.gy_effects = 0.15;
	generic.spell_trap = 0.2;
	generic.searches = 0.4;
	generic.special_summons = 0.5;
	std::map<uint32_t, int> counts;
	for(auto c : d.main)
		++counts[c];
	for(auto& [code, n] : counts) {
		auto r = classify(db, code, sets);
		double best = 0;
		const Interrupt* bi = nullptr;
		for(auto& in : r.interrupts)
			if(in.kind != Interrupt::Extender && interrupt_value(in, generic) > best)
				best = interrupt_value(in, generic), bi = &in;
		if(bi)
			std::printf("    %dx %-45s %s from %s (%.2f)%s\n", n, db.name(db.script_id(code)).c_str(), bi->name(),
			            (bi->range & LOCATION_HAND) ? "hand" : (bi->range & LOCATION_GRAVE) ? "GY" : (bi->range & LOCATION_SZONE) ? "S/T zone" : "field",
			            best, r.engine ? " [engine]" : "");
		if(r.from_hand && (r.hand_lock || r.hand_lock_locs)) {
			std::string l;
			static const std::pair<uint32_t, const char*> attrs[] = {{ATTRIBUTE_EARTH, "EARTH"}, {ATTRIBUTE_WATER, "WATER"},
			                                                          {ATTRIBUTE_FIRE, "FIRE"},   {ATTRIBUTE_WIND, "WIND"},
			                                                          {ATTRIBUTE_LIGHT, "LIGHT"}, {ATTRIBUTE_DARK, "DARK"}};
			for(auto& [b, n] : attrs)
				if(r.hand_lock & b)
					l += std::string(l.empty() ? "" : ", ") + n;
			if(r.hand_lock_locs) {
				std::string w;
				if(r.hand_lock_locs & LOCATION_HAND)
					w += "hand";
				if(r.hand_lock_locs & LOCATION_GRAVE)
					w += std::string(w.empty() ? "" : ", ") + "GY";
				if(r.hand_lock_locs & LOCATION_REMOVED)
					w += std::string(w.empty() ? "" : ", ") + "banishment";
				l += std::string(l.empty() ? "" : "; ") + "monsters in the " + w;
			}
			std::printf("    %dx %-45s from the hand locks: %s\n", n, db.name(db.script_id(code)).c_str(), l.c_str());
		}
		if(!r.tiers.empty() || r.rider_type || !r.gy_target.empty()) {
			std::printf("    %dx %-45s depends on the board:", n, db.name(db.script_id(code)).c_str());
			if(!r.tiers.empty()) {
				std::printf(" tiers by \"%s\"%s in 0x%x:", r.tier_name.c_str(), r.tier_monsters ? " monsters" : "", r.tier_loc);
				for(auto& t : r.tiers)
					std::printf(" %d+ %.2f", t.min, t.value);
			}
			if(r.rider_type)
				std::printf(" (needs a 0x%x monster for its last part)", r.rider_type);
			if(!r.gy_target.empty())
				std::printf(" (a \"%s\" monster in the GY to target)", r.gy_target.c_str());
			std::printf("\n");
		}
	}
	return 0;
}

int cmd_proxy(const CardDB& db, const Args& a) {
	if(a.pos.size() < 2)
		return usage();
	Deck d;
	std::string err;
	if(!load_ydk(a.pos[1], d, &err)) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	int n = a.pos.size() > 2 ? std::stoi(a.pos[2]) : 5;
	std::mt19937_64 rng(std::stoull(a.get("seed", std::to_string(std::random_device{}()))));
	for(int i = 0; i < n; ++i) {
		auto h = sample_hand(d.main, 5, rng);
		std::string line;
		for(auto c : h)
			line += (line.empty() ? "" : "; ") + db.name(db.script_id(c));
		std::printf("hand0: %s\n", line.c_str());
	}
	return 0;
}

SearchConfig search_config(const Args& a) {
	SearchConfig s;
	s.iterations = std::stoi(a.get("iterations", "3000"));
	s.seconds = std::stod(a.get("seconds", "60"));
	s.threads = std::stoi(a.get("threads", "0"));
	s.horizon_turns = std::stoi(a.get("horizon", "0"));
	return s;
}

int cmd_analyze(const CardDB& db, ScriptCache& scripts, const Args& a) {
	if(a.pos.size() < 2)
		return usage();
	Scenario sc;
	std::string err;
	if(!load_scenario(db, a.pos[1], sc, &err)) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	AnalysisConfig cfg;
	cfg.search = search_config(a);
	if(a.has("library")) {  // the deck's combo pieces (as the app passes them)
		std::ifstream lf(a.get("library", ""));
		std::stringstream ls;
		ls << lf.rdbuf();
		auto v = json::Value::parse(ls.str());
		cfg.search.guide = std::make_shared<PieceGuide>(parse_library(db, v.is_array() ? v : v["library"]), &db);
	}
	cfg.determinizations = std::stoi(a.get("samples", "12"));
	cfg.opener_seconds = std::stod(a.get("openers", "0"));  // the ways to start the turn against their hand traps
	cfg.lines = std::stoi(a.get("lines", "3"));
	cfg.verify = !a.has("no-verify");
	cfg.verify_iterations = std::stoi(a.get("verify-iterations", "400"));
	bool quiet = a.has("quiet") || a.has("json");
	auto res = analyze(db, scripts, sc, cfg, [&](const std::string& s) {
		if(!quiet)
			std::fprintf(stderr, "%s\n", s.c_str());
	});
	std::string text = a.has("json") ? res.to_json() : res.to_text();
	if(a.has("out")) {
		std::ofstream(a.get("out")) << text << "\n";
		std::fprintf(stderr, "wrote %s\n", a.get("out").c_str());
	} else {
		std::printf("%s\n", text.c_str());
	}
	return 0;
}

// openers <state.txt> [--library lib.json] [--top 4] [--only a,b] [--repeat 4] [--plan-seconds 8]
//   [--restarts 2] [--iterations N] [--lines]
// How reliably the line after each way to start the turn is found: each opener planned --repeat
// times (independent seeds), its end-of-turn score each time, the spread, the best line.
int cmd_openers(const CardDB& db, ScriptCache& scripts, const Args& a) {
	if(a.pos.size() < 2)
		return usage();
	Scenario sc;
	std::string err;
	if(!load_scenario(db, a.pos[1], sc, &err)) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	SearchConfig cfg = search_config(a);
	if(cfg.horizon_turns <= 0)
		cfg.horizon_turns = 1;
	if(a.has("library")) {
		std::ifstream lf(a.get("library", ""));
		std::stringstream ls;
		ls << lf.rdbuf();
		auto v = json::Value::parse(ls.str());
		cfg.guide = std::make_shared<PieceGuide>(parse_library(db, v.is_array() ? v : v["library"]), &db);
	}
	Evaluator eval(db, sc.decks[0], sc.decks[1]);
	Searcher searcher(db, scripts, eval, declare_pool(sc));
	RootState root{make_setup(sc, 0), {}};
	auto starts = searcher.list_openers(root, sc.me, cfg);
	const int top = std::stoi(a.get("top", "4")), repeat = std::stoi(a.get("repeat", "4")), restarts = std::stoi(a.get("restarts", "2"));
	const double secs = std::stod(a.get("plan-seconds", "8"));
	std::vector<std::string> only;
	if(a.has("only")) {
		std::stringstream os(a.get("only", ""));
		for(std::string x; std::getline(os, x, ',');)
			only.push_back(x);
	}
	int shown = 0;
	for(const auto& st : starts) {
		if(!only.empty() && std::none_of(only.begin(), only.end(), [&](const std::string& x) { return st.label.find(x) != std::string::npos; }))
			continue;
		if(only.empty() && shown >= top)
			break;
		++shown;
		std::vector<double> v;
		Trajectory best;
		for(int r = 0; r < repeat; ++r) {
			Trajectory t = st.prefix;
			SearchConfig c = cfg;
			c.seed = static_cast<uint64_t>(r) * 7919u + 1;
			if(!searcher.plan_opener(root, t, st.prefix.steps.size(), sc.me, c, secs, restarts)) {
				v.push_back(-1);
				continue;
			}
			v.push_back(t.reward);
			if(best.steps.empty() || t.reward > best.reward)
				best = t;
		}
		double sum = 0, lo = 2, hi = -2;
		int n = 0;
		for(double x : v)
			if(x >= 0)
				sum += x, ++n, lo = std::min(lo, x), hi = std::max(hi, x);
		std::printf("%-70s", st.label.substr(0, 70).c_str());
		for(double x : v)
			std::printf(" %.3f", x);
		if(n)
			std::printf("   mean %.3f, spread %.3f\n", sum / n, hi - lo);
		else
			std::printf("   nothing found\n");
		if(a.has("lines") && !best.steps.empty())
			for(const auto& l : describe(best, sc.me, true))
				std::printf("      | %s\n", l.substr(0, 150).c_str());
		std::fflush(stdout);
	}
	return 0;
}

// book-keys <deck.ydk> [--samples 20000] [--top 30] [--book book.json]: the keys of the deck's opening
// hands (its engine cards), in the order the book builds them, with the share of hands each covers.
// book <deck.ydk> [--book old.json] [--out book.json] [--minutes 70] [--per-key 60] [--refresh 0.1]
//   [--library lib.json] [--only "card,card"] [--max-keys N] [--built name] [--seed S]: the opening
//   book (book.h): each key built until its builds agree (--builds a run, default 3), in order, until
//   --minutes (--refresh of the time adds a build to the settled entries built longest ago). Saved
//   after each build. --only: that key, --builds times (default 1).
int cmd_book(const CardDB& db, ScriptCache& scripts, const Args& a, bool keys_only) {
	if(a.pos.size() < 2)
		return usage();
	Deck deck;
	std::string err;
	if(!load_ydk(a.pos[1], deck, &err)) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	Evaluator ev(db, deck, deck);
	const uint64_t seed = std::stoull(a.get("seed", "1"));
	auto hk = opening_keys(db, ev, deck, 5, std::stoi(a.get("samples", "20000")), seed);
	OpeningBook book;
	book.deck = deck.name;
	if(a.has("book")) {
		std::ifstream f(a.get("book", ""));
		std::stringstream ss;
		ss << f.rdbuf();
		if(!ss.str().empty() && !book.parse(db, ss.str(), &err))
			std::fprintf(stderr, "can't read %s: %s\n", a.get("book", "").c_str(), err.c_str());
		book.deck = deck.name;
	}
	// An entry reduced to one build (its averages): it plays again once a build agrees with it.
	auto one_build = [&](BookEntry& e) {
		std::stable_sort(e.lines.begin(), e.lines.end(), [](const BookLine& x, const BookLine& y) { return x.mean_held() > y.mean_held(); });
		for(size_t i = 0; i < e.lines.size(); ++i) {
			BookLine& l = e.lines[i];
			l.held_sum = l.mean_held();
			l.clean_sum = l.mean_clean();
			l.builds = 1;
			l.wins = i == 0 ? 1 : 0;
		}
		e.builds = 1;
	};
	// --carry: the book is an older list's of the deck (a player's updated list, or another list of the
	// archetype: 9 Dec, Elfnote's update reset its book from 40 settled entries of 48 to none). Its
	// entries whose hand cards are all still in the deck, as many copies, are kept, with the lines that
	// play only cards still in it; each counts as one build (its averages), so it plays again only
	// once a build with this list agrees. The filler is this deck's (the line doesn't use it).
	const std::string cards = book_cards(db, deck);
	if(a.has("carry") && !book.cards.empty() && book.cards == cards)
		std::printf("carried over from %s: the same cards (a renamed list), the book kept whole\n", a.get("book", "").c_str());
	else if(a.has("carry")) {
		std::map<uint32_t, int> copies;
		std::set<uint32_t> has;
		for(const auto* part : {&deck.main, &deck.extra, &deck.side})
			for(uint32_t c : *part) {
				const uint32_t s = db.script_id(c);
				if(part == &deck.main)
					++copies[s];
				has.insert(c);
				has.insert(s);
				has.insert(db.official_id(s));
			}
		auto in_deck = [&](uint32_t c) {
			const CardInfo* ci = c ? db.get(c) : nullptr;
			return !c || has.count(c) || has.count(db.script_id(c)) || (ci && (ci->type & 0x4000));  // (tokens: TYPE_TOKEN)
		};
		const size_t before = book.entries.size();
		std::vector<BookEntry> kept;
		for(auto& e : book.entries) {
			std::map<uint32_t, int> need;
			for(uint32_t c : e.key)
				++need[c];
			if(std::any_of(need.begin(), need.end(), [&](const auto& n) { return copies[n.first] < n.second; }))
				continue;
			e.lines.erase(std::remove_if(e.lines.begin(), e.lines.end(), [&](const BookLine& l) {
				              return std::any_of(l.steps.begin(), l.steps.end(), [&](const Step& s) {
					              return s.player == 0 && (!in_deck(s.code) || !std::all_of(s.picks.begin(), s.picks.end(), in_deck));
				              });
			              }),
			              e.lines.end());
			if(e.lines.empty())
				continue;
			one_build(e);
			kept.push_back(std::move(e));
		}
		book.entries = std::move(kept);
		std::printf("carried over from %s: %zu of %zu entries (each to be confirmed by a build)\n", a.get("book", "").c_str(),
		            book.entries.size(), before);
	}
	// Lines that need the opponent to answer their End Phase (bounced_back), or Set a Spell and
	// activate it later (set_then_activated: 10 Dec, Filippo) are dropped; an entry whose best line
	// did is built again. A book from before version 2 (its fillers were the hand traps alone, and not
	// played) has its entries reduced to one build each: they play again once a build agrees.
	{
		size_t lines = 0, entries = 0, relabelled = 0;
		const bool upgrade = book.version < OpeningBook::VERSION && !book.entries.empty();
		std::vector<BookEntry> kept;
		for(auto& e : book.entries) {
			auto dropped = [&](const BookLine& l) {
				Trajectory t;
				t.steps = l.steps;
				return bounced_back(t, 0) || set_then_activated(t, 0, db);
			};
			// (11 Dec: lines that activate the filler's hand trap dropped; lines named by the key's first play)
			e.lines.erase(std::remove_if(e.lines.begin(), e.lines.end(),
			                             [&](const BookLine& l) { return book_uses_filler_trap(db, ev, e.key, l.steps); }),
			              e.lines.end());
			if(book_relabel(db, e))
				++relabelled;
			if(e.lines.empty() || dropped(e.lines.front())) {
				++entries;
				continue;
			}
			const size_t n = e.lines.size();
			e.lines.erase(std::remove_if(e.lines.begin(), e.lines.end(), dropped), e.lines.end());
			lines += n - e.lines.size();
			if(upgrade)
				one_build(e);
			kept.push_back(std::move(e));
		}
		book.entries = std::move(kept);
		if(entries || lines)
			std::printf("%zu entries whose best line is no longer played dropped (built again), %zu other lines of that kind\n", entries, lines);
		if(upgrade)
			std::printf("book version %d: its %zu entries reduced to one build each (to be confirmed)\n", book.version, book.entries.size());
		if(relabelled)
			std::printf("%zu entries' lines named by the key's first play (openings merged)\n", relabelled);
		book.version = OpeningBook::VERSION;
		book.cards = cards;
	}
	auto names = [&](const std::vector<uint32_t>& k) {
		std::string o;
		for(uint32_t c : k)
			o += (o.empty() ? "" : ", ") + db.name(c);
		return o;
	};
	auto report = [&](const char* what) {
		auto [ex, any] = hk.coverage(book);
		std::printf("%s: %zu entries, %zu settled; %.0f%% of opening hands have a settled one of their own, %.0f%% one for all or part of their engine cards\n",
		            what, book.size(), book.settled(), 100 * ex, 100 * any);
	};
	if(keys_only) {
		const int top = std::stoi(a.get("top", "30"));
		int empty = 0;
		for(const auto& k : hk.sampled)
			empty += k.empty();
		std::printf("%zu keys from %d sampled hands (%d with no engine card)\n", hk.keys.size(), hk.samples, empty);
		for(int i = 0; i < top && i < static_cast<int>(hk.keys.size()); ++i)
			std::printf("%4d  exact %5.1f%%  in %5.1f%%  %s%s\n", i + 1, 100.0 * hk.keys[i].exact / hk.samples, 100.0 * hk.keys[i].covers / hk.samples,
			            names(hk.keys[i].key).c_str(), book.exact(hk.keys[i].key) ? "  [in the book]" : "");
		report("book");
		return 0;
	}
	SearchConfig cfg = search_config(a);
	if(a.has("library")) {
		std::ifstream lf(a.get("library", ""));
		std::stringstream ls;
		ls << lf.rdbuf();
		auto v = json::Value::parse(ls.str());
		cfg.guide = std::make_shared<PieceGuide>(parse_library(db, v.is_array() ? v : v["library"]), &db);
	}
	const double budget = std::stod(a.get("minutes", "90")) * 60, per_key = std::stod(a.get("per-key", "120"));
	const double refresh = std::stod(a.get("refresh", "0.1"));
	const int max_keys = std::stoi(a.get("max-keys", "100000"));
	const std::string out = a.get("out", "book.json"), built = a.get("built", "");
	// (the hands are sampled with --seed; --build-seed changes only the searches: the same keys built anew)
	const uint64_t build_seed = std::stoull(a.get("build-seed", a.get("seed", "1")));
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
	// Each key is built until its builds agree (book_settled): up to 3 builds a run, 5 in all, keys in
	// order; first --refresh of the time rebuilds the settled entries built longest ago (one more
	// build each: the planner, the board score and the format move on).
	std::vector<std::vector<uint32_t>> keys;
	if(a.has("only")) {
		std::vector<uint32_t> k;
		std::stringstream os(a.get("only", ""));
		for(std::string x; std::getline(os, x, ',');)
			if(uint32_t c = resolve_card(db, x, deck.main))
				k.push_back(db.script_id(c));
		std::sort(k.begin(), k.end());
		keys.push_back(k);
	} else {
		for(const auto& k : hk.keys)
			keys.push_back(k.key);
	}
	int added = 0, rebuilt = 0, builds = 0;
	report("book before");
	auto build = [&](const std::vector<uint32_t>& key) {
		const bool had = book.exact(key) != nullptr;
		// the filler: a draw from the deck's non-engine cards, its own for each build of each key
		uint64_t kh = build_seed + static_cast<uint64_t>(builds) * 7919u;
		for(uint32_t c : key)
			kh = (kh ^ c) * 1099511628211ull;
		if(const BookEntry* was = book.exact(key))
			kh ^= static_cast<uint64_t>(was->builds) * 0x9e3779b97f4a7c15ull;
		const auto filler = draw_filler(hk, 5 - std::min<size_t>(5, key.size()), kh);
		// the lines the book has for this hand: the entry's own, then those of its smaller keys whose best
		// line plays (11 Dec: a build starts from them, so it can't lose a combo an earlier one found)
		std::vector<std::vector<Step>> known;
		if(const BookEntry* was = book.exact(key))
			for(const auto& l : was->lines)
				known.push_back(l.steps);
		for(const auto& o : book.entries) {
			if(o.key.size() >= key.size() || o.lines.empty() || !o.lines.front().plays() ||
			   !std::includes(key.begin(), key.end(), o.key.begin(), o.key.end()))
				continue;
			for(size_t i = 0; i < o.lines.size() && i < 2; ++i)
				if(o.lines[i].plays())
					known.push_back(o.lines[i].steps);
		}
		auto e = build_book_entry(db, scripts, deck, key, filler, cfg, per_key, build_seed + static_cast<uint64_t>(builds) * 7919u,
		                          [](const std::string& m) { std::printf("%s\n", m.c_str()); std::fflush(stdout); }, hk.hand_traps, known);
		++builds;
		e.built = built;
		if(e.lines.empty())
			return false;
		book.add_build(std::move(e));
		(had ? rebuilt : added)++;
		std::ofstream(out) << book.to_json(db);
		return true;
	};
	auto time_left = [&] { return elapsed() + per_key <= budget || builds == 0; };
	if(!a.has("only")) {
		std::vector<const BookEntry*> old;
		for(const auto& e : book.entries)
			if(book_settled(e))
				old.push_back(&e);
		std::stable_sort(old.begin(), old.end(), [](const BookEntry* x, const BookEntry* y) { return x->day < y->day; });
		std::vector<std::vector<uint32_t>> refresh_keys;
		for(size_t i = 0; i < old.size() && i < static_cast<size_t>(budget * refresh / per_key); ++i)
			refresh_keys.push_back(old[i]->key);
		for(const auto& k : refresh_keys)
			if(time_left())
				build(k);
	}
	const int per_run = std::stoi(a.get("builds", a.has("only") ? "1" : "3"));
	int keys_done = 0;
	for(const auto& k : keys) {
		if(!time_left() || keys_done >= max_keys)
			break;
		const BookEntry* e = book.exact(k);
		if(e && (book_settled(*e) || e->builds >= 8) && !a.has("only"))
			continue;
		++keys_done;
		for(int n = 0; n < per_run && time_left(); ++n) {
			if(!build(k))
				break;
			e = book.exact(k);
			if(!a.has("only") && e && (book_settled(*e) || e->builds >= 8))
				break;
		}
	}
	std::ofstream(out) << book.to_json(db);
	std::printf("%d builds: %d new entries, %d more builds of earlier ones, in %.0f min\n", builds, added, rebuilt, elapsed() / 60);
	report("book");
	return 0;
}

int cmd_side(const CardDB& db, ScriptCache& scripts, const Args& a) {
	if(a.pos.size() < 3)
		return usage();
	Deck mine, theirs;
	std::string err;
	if(!load_ydk(a.pos[1], mine, &err) || !load_ydk(a.pos[2], theirs, &err)) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	auto opp = profile_deck(db, theirs);
	BoardShape shape;
	int sim = std::stoi(a.get("simulate", "0"));
	if(sim > 0) {
		std::fprintf(stderr, "simulating %d opening turns for %s...\n", sim, theirs.name.c_str());
		shape = simulate_board_shape(db, scripts, theirs, mine, sim, std::stoi(a.get("iterations", "400")), nullptr,
		                             [](int s, const BoardShape&, int monsters, int st_up, int st_set) {
			                             std::fprintf(stderr, "  sample %d: %d monsters, %d S/T face-up, %d set\n", s,
			                                          monsters, st_up, st_set);
		                             });
	}
	std::printf("%s vs %s\n  they rely on: %s\n", mine.name.c_str(), theirs.name.c_str(), opp.summary().c_str());
	if(shape.samples)
		std::printf("  their simulated first-turn boards: %.1f monsters, %.1f face-up S/T-zone cards, %.1f set cards, %.1f hand traps kept\n",
		            shape.monsters, shape.st_faceup, shape.st_set, shape.hand_traps);
	for(bool first : {true, false}) {
		auto plan = plan_side(db, mine, theirs, opp, shape, first);
		std::printf("\nGoing %s:\n", first ? "first" : "second");
		if(plan.swaps.empty())
			std::printf("  no swaps clearly improve the deck\n");
		std::map<uint32_t, int> outs, ins;
		for(auto& s : plan.swaps) {
			++outs[s.out];
			++ins[s.in];
		}
		auto why = [&](const std::vector<CardValue>& list, uint32_t code) {
			for(auto& v : list)
				if(v.code == code)
					return v.why + " (" + std::to_string(v.value).substr(0, 4) + ")";
			return std::string();
		};
		for(auto& [code, n] : ins)
			std::printf("  + %dx %-42s %s\n", n, db.name(db.script_id(code)).c_str(), why(plan.side_values, code).c_str());
		for(auto& [code, n] : outs)
			std::printf("  - %dx %-42s %s\n", n, db.name(db.script_id(code)).c_str(), why(plan.flex_values, code).c_str());
	}
	return 0;
}

}  // namespace

int main(int argc, char** argv) {
	Args a = parse(argc, argv);
	if(a.pos.empty())
		return usage();
	CardDB db;
	std::string err;
	if(!db.load(a.get("data", "data"), &err)) {
		std::fprintf(stderr, "%s\n", err.c_str());
		return 1;
	}
	const std::string& cmd = a.pos[0];
	if(cmd == "bench") {
		if(a.pos.size() < 2)
			return usage();
		return run_bench(a.pos[1], a.get("data", "data"), a.get("scripts", "third_party/CardScripts"), a.opt);
	}
	if(cmd == "followall") {
		// Each line: a game the app uploaded (its YGO Omega replay's moves and decks, the follow
		// request of docs/api.md). Writes the training positions and one summary line per game.
		if(a.pos.size() < 2 || a.get("out", "").empty())
			return usage();
		int shard = 1, shards = 1;
		std::sscanf(a.get("shard", "1/1").c_str(), "%d/%d", &shard, &shards);
		Engine engine(a.get("data", "data"), a.get("scripts", "third_party/CardScripts"));
		std::ifstream in(a.pos[1]);
		std::ofstream out(a.get("out", "")), sum(a.get("summary", "/dev/null"));
		// --examples: also the players' moves as move-policy examples, judged by the engine (human.h)
		const std::string ex_path = a.get("examples", "");
		std::ofstream exo;
		std::unique_ptr<ScriptCache> ex_scripts;
		HumanExampleConfig hc;
		hc.game_seconds = std::stod(a.get("example-seconds", "30"));
		// at most this long on examples in all (seconds); the games after are followed without them,
		// and a "hexdone" line marks the games that got theirs (follow_cache.py follows the others
		// again next run)
		const double ex_budget = std::stod(a.get("example-budget", "1e9"));
		const auto ex_t0 = std::chrono::steady_clock::now();
		if(!ex_path.empty()) {
			exo.open(ex_path);
			ex_scripts = std::make_unique<ScriptCache>(a.get("scripts", "third_party/CardScripts"));
		}
		int examples = 0, judged = 0, ex_crashed = 0;
		double ex_weight = 0;
		std::string line;
		int n = 0, done = 0, complete = 0, positions = 0;
		while(std::getline(in, line)) {
			if(line.empty())
				continue;
			const json::Value req = json::Value::parse(line);
			const std::string game = req["game"].str();
			if(game.empty() || static_cast<int>(std::hash<std::string>{}(game) % static_cast<size_t>(shards)) != shard - 1)
				continue;
			++n;
			std::string request = line;
			if(ex_scripts && !request.empty() && request[0] == '{')
				request = "{\"want_replay\":true," + request.substr(1);
			const json::Value r = json::Value::parse(engine.follow_replay(request));
			if(!r.is_object() || !r["error"].is_null())
				continue;
			++done;
			out << r["jsonl"].str();
			if(ex_scripts && r["replay"].is_object() &&
			   std::chrono::duration<double>(std::chrono::steady_clock::now() - ex_t0).count() < ex_budget) {
				out.flush();
				HumanExampleStats hs;
				bool crashed = false;
#ifdef __unix__
				// in a child process: a crash of the rules core in one of the searches (a card
				// script, seen on 1 Dec in a D/D game) loses this game's examples, not the shard's
				// remaining games
				const std::string tmp = ex_path + ".game";
				const pid_t pid = fork();
				if(pid == 0) {
					std::ofstream t(tmp);
					HumanExampleStats cs;
					hc.on_example = [&t](const std::string& e) { t << e << "\n" << std::flush; };  // kept if a later search crashes
					human_examples(db, *ex_scripts, r["replay"], game, hc, &cs);
					t << "{\"kind\":\"stats\",\"examples\":" << cs.examples << ",\"decisions\":" << cs.decisions
					  << ",\"weight\":" << cs.weight << "}\n";
					t.close();
					std::_Exit(0);
				}
				int status = 0;
				if(pid < 0 || waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
					crashed = true;
					std::fprintf(stderr, "%s: judging the players' moves crashed (signal %d): the examples before it kept\n", game.c_str(),
					             WIFSIGNALED(status) ? WTERMSIG(status) : 0);
				}
				{
					std::ifstream t(tmp);
					std::string l;
					while(std::getline(t, l)) {
						const json::Value v = json::Value::parse(l);
						if(!v.is_object())
							continue;  // (a line cut by the crash)
						if(v["kind"].str() == "stats") {
							hs.decisions = static_cast<int>(v["decisions"].integer(0));
						} else {
							exo << l << "\n";
							++hs.examples;
							hs.weight += v["w"].num(0) / kHumanScale;
						}
					}
				}
				std::remove(tmp.c_str());
#else
				for(const auto& e : human_examples(db, *ex_scripts, r["replay"], game, hc, &hs))
					exo << e << "\n";
#endif
				// (a game that crashed counts as judged: following it again would crash again)
				exo << "{\"kind\":\"hexdone\",\"game\":" << json::quote(game) << ",\"examples\":" << hs.examples
				    << (crashed ? ",\"crashed\":true" : "") << "}\n";
				exo.flush();
				examples += hs.examples, judged += hs.decisions, ex_weight += hs.weight;
				ex_crashed += crashed;
			}
			positions += static_cast<int>(r["positions"].integer(0));
			complete += r["complete"].boolean() ? 1 : 0;
			sum << "{\"kind\":\"follow\",\"game\":" << json::quote(game) << ",\"turns\":" << r["turns"].integer(0)
			    << ",\"turns_followed\":" << r["turns_followed"].integer(0) << ",\"events\":" << r["events"].integer(0)
			    << ",\"followed\":" << r["followed"].integer(0) << ",\"complete\":" << (r["complete"].boolean() ? "true" : "false")
			    << ",\"winner\":" << r["winner"].integer(-1) << ",\"stopped\":" << json::quote(r["stopped"].str())
			    << ",\"stop_turn\":" << r["stop_turn"].integer(0) << ",\"stop_next\":" << json::quote(r["stop_next"].str())
			    << ",\"follow_version\":" << r["follow_version"].integer(0) << "}\n";
		}
		std::printf("shard %d/%d: %d games, %d followed, %d to the end, %d positions\n", shard, shards, n, done, complete, positions);
		if(ex_scripts)
			std::printf("shard %d/%d: %d of the players' moves judged, %d examples (average weight %.2f), %d games crashed while judging\n",
			            shard, shards, judged, examples, examples ? ex_weight / examples : 0.0, ex_crashed);
		return 0;
	}
	if(cmd == "sims") {
		// Each line: a duel a person played against the bot in the app's simulator, shared from its
		// training screen ({"game","setup","responses","human":0|1}). Every card is known, so its
		// positions are start positions for self-play, and the person's moves (never the bot's) are
		// move-policy examples weighed by the engine's judgement of them (human.h).
		if(a.pos.size() < 2)
			return usage();
		ScriptCache scripts(a.get("scripts", "third_party/CardScripts"));
		std::ifstream in(a.pos[1]);
		std::ofstream so(a.get("starts", "/dev/null")), exo;
		const std::string ex_path = a.get("examples", "");
		if(!ex_path.empty())
			exo.open(ex_path);
		const double ex_budget = std::stod(a.get("example-budget", "1e9"));
		const auto t0 = std::chrono::steady_clock::now();
		HumanExampleConfig hc;
		hc.game_seconds = std::stod(a.get("example-seconds", "30"));
		int games = 0, bad = 0, starts = 0, examples = 0, judged = 0;
		std::set<std::string> seen;
		std::string line;
		while(std::getline(in, line)) {
			if(line.empty())
				continue;
			const json::Value v = json::Value::parse(line);
			const std::string game = v["game"].str();
			const int human = static_cast<int>(v["human"].integer(-1));
			if(!v.is_object() || game.empty() || !seen.insert(game).second)
				continue;
			++games;
			std::string err;
			const auto st = replay_starts(db, scripts, v, 6, &err);
			if(!err.empty()) {
				++bad;
				continue;
			}
			for(const auto& l : st)
				so << l << "\n";
			starts += static_cast<int>(st.size());
			if(!ex_path.empty() && (human == 0 || human == 1) &&
			   std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < ex_budget) {
				hc.players = 1 << human;
				HumanExampleStats hs;
				for(const auto& e : human_examples(db, scripts, v, "sim-" + game, hc, &hs))
					exo << e << "\n";
				exo.flush();
				examples += hs.examples, judged += hs.decisions;
			}
		}
		std::printf("%d simulator duels (%d unreadable): %d start positions, %d of the person's moves judged, %d examples\n", games, bad,
		            starts, judged, examples);
		return 0;
	}
	if(cmd == "json") {
		if(a.pos.size() < 3)
			return usage();
		std::ifstream f(a.pos[2]);
		std::stringstream ss;
		ss << f.rdbuf();
		Engine engine(a.get("data", "data"), a.get("scripts", "third_party/CardScripts"));
		const std::string& what = a.pos[1];
		std::string out = what == "analyze" ? engine.analyze(ss.str())
		                  : what == "profile" ? engine.profile(ss.str())
		                  : what == "side" ? engine.side(ss.str())
		                  : what == "reference" ? engine.reference(ss.str())
		                  : what == "tree" ? engine.combo_tree(ss.str())
		                  : what == "lines" ? engine.video_lines(ss.str())
		                  : what == "positions" ? engine.replay_positions(ss.str())
		                  : what == "follow" ? engine.follow_replay(ss.str())
		                  : std::string("{\"error\":\"unknown call\"}");
		std::printf("%s\n", out.c_str());
		return out.rfind("{\"error\"", 0) == 0 ? 1 : 0;
	}
	ScriptCache scripts(a.get("scripts", "third_party/CardScripts"));
	if(cmd == "netcheck") {
		if(a.pos.size() < 3)
			return usage();
		return run_netcheck(a.pos[1], a.pos[2]);
	}
	if(cmd == "selfplay" || cmd == "arena") {
		if(a.pos.size() < 2)
			return usage();
		std::vector<std::string> decks(a.pos.begin() + 1, a.pos.end());
		return cmd == "selfplay" ? run_selfplay(decks, db, scripts, a.opt) : run_arena(decks, db, scripts, a.opt);
	}
	if(cmd == "library") {
		if(a.pos.size() < 2)
			return usage();
		return run_library(a.pos[1], db, scripts, a.opt);
	}
	if(cmd == "pool-merge") {
		if(a.pos.size() < 2)
			return usage();
		return run_pool_merge(std::vector<std::string>(a.pos.begin() + 1, a.pos.end()), db, a.opt);
	}
	if(cmd == "nonengine") {
		if(a.pos.size() < 2)
			return usage();
		return run_nonengine(std::vector<std::string>(a.pos.begin() + 1, a.pos.end()), db);
	}
	if(cmd == "policy-train") {
		if(a.pos.size() < 2)
			return usage();
		return run_policy_train(std::vector<std::string>(a.pos.begin() + 1, a.pos.end()), db, a.opt);
	}
	if(cmd == "triggers") {
		// ygoe-cli triggers deck.ydk | passcode ...: each card's triggers (trigger.h), one per line
		if(a.pos.size() < 2)
			return usage();
		std::vector<uint32_t> codes;
		for(size_t i = 1; i < a.pos.size(); ++i) {
			if(a.pos[i].find_first_not_of("0123456789") == std::string::npos) {
				codes.push_back(static_cast<uint32_t>(std::stoul(a.pos[i])));
				continue;
			}
			Deck d;
			std::string err;
			if(!load_ydk(a.pos[i], d, &err)) {
				std::fprintf(stderr, "%s\n", err.c_str());
				return 1;
			}
			for(const auto* v : {&d.main, &d.extra, &d.side})
				for(uint32_t c : *v)
					if(std::find(codes.begin(), codes.end(), c) == codes.end())
						codes.push_back(c);
		}
		for(uint32_t c : codes) {
			const CardInfo* ci = db.get(db.script_id(c));
			if(!ci)
				continue;
			auto ts = triggers_of(*ci);
			if(ts.empty())
				continue;
			std::printf("%s (%u)\n", db.name(db.script_id(c)).c_str(), c);
			for(const auto& t : ts)
				std::printf("  - %s\n", describe(t).c_str());
			if(double f = floats(*ci))
				std::printf("  leaves something behind when removed: %.2f\n", f);
		}
		return 0;
	}
	if(cmd == "bridges" || cmd == "reachscan") {
		// ygoe-cli bridges deck.ydk [--reach data/reach.tsv]: the deck's bridge cards (reach.h)
		// ygoe-cli reachscan a.ydk b.ydk ... [--shard I/N] [--out reach.tsv]: what each card of
		// these lists can reach, tried in the rules core against all of them (the card pool)
		if(a.pos.size() < 2)
			return usage();
		std::vector<Deck> decks;
		for(size_t i = 1; i < a.pos.size(); ++i) {
			Deck d;
			std::string err;
			if(!load_ydk(a.pos[i], d, &err)) {
				std::fprintf(stderr, "%s\n", err.c_str());
				return 1;
			}
			decks.push_back(std::move(d));
		}
		if(cmd == "bridges") {
			ReachTable table;
			const bool have = table.load(a.get("reach", "data/reach.tsv"));
			std::printf("%s\n", find_bridges(db, scripts, decks[0], have ? &table : nullptr).to_json(db).c_str());
			return 0;
		}
		std::vector<uint32_t> main_pool, extra_pool, all;
		for(const auto& d : decks)
			for(const auto* v : {&d.main, &d.extra, &d.side})
				for(uint32_t c : *v) {
					if(std::find(all.begin(), all.end(), c) != all.end())
						continue;
					all.push_back(c);
					const CardInfo* ci = db.get(db.script_id(c));
					if(!ci)
						continue;
					(ci->is_extra_deck() ? extra_pool : main_pool).push_back(c);
				}
		std::sort(all.begin(), all.end());
		int shard = 0, shards = 1;
		std::sscanf(a.get("shard", "0/1").c_str(), "%d/%d", &shard, &shards);
		std::FILE* out = std::fopen(a.get("out", "/dev/stdout").c_str(), "w");
		if(!out)
			return 1;
		size_t done = 0;
		for(size_t i = 0; i < all.size(); ++i) {
			if(static_cast<int>(i % static_cast<size_t>(std::max(1, shards))) != shard)
				continue;
			for(const auto& e : probe_card(db, scripts, all[i], main_pool, extra_pool))
				std::fprintf(out, "%u\t%u\t%u\n", e.from, e.to, e.how);
			std::fflush(out);
			if(++done % 25 == 0)
				std::fprintf(stderr, "%zu cards\n", done);
		}
		// what pairs of each list's monsters can be materials for
		if(shard == 0)
			for(const auto& d : decks)
				for(const auto& e : probe_materials(db, scripts, d))
					std::fprintf(out, "%u\t%u\t%u\n", e.from, e.to, e.how);
		std::fclose(out);
		return 0;
	}
	if(cmd == "followtest") {
		// ygoe-cli followtest a.ydk b.ydk [--seed N] [--turns T] [--games G]: random games, recorded
		// as YGO Omega would have, followed back (follow.h)
		if(a.pos.size() < 3)
			return usage();
		Deck d0, d1;
		std::string err;
		if(!load_ydk(a.pos[1], d0, &err) || !load_ydk(a.pos[2], d1, &err)) {
			std::fprintf(stderr, "%s\n", err.c_str());
			return 1;
		}
		const uint64_t seed = std::stoull(a.get("seed", "1"));
		const int games = std::stoi(a.get("games", "1"));
		for(int g = 0; g < games; ++g)
			std::printf("%s\n", follow_selftest(db, scripts, d0, d1, seed + static_cast<uint64_t>(g), std::stoi(a.get("turns", "6"))).c_str());
		return 0;
	}
	if(cmd == "analyze")
		return cmd_analyze(db, scripts, a);
	if(cmd == "openers")
		return cmd_openers(db, scripts, a);
	if(cmd == "book-keys")
		return cmd_book(db, scripts, a, true);
	if(cmd == "book")
		return cmd_book(db, scripts, a, false);
	if(cmd == "profile")
		return cmd_profile(db, a);
	if(cmd == "side")
		return cmd_side(db, scripts, a);
	if(cmd == "policy-bench") {
		// policy-bench train.ydk[,more.ydk] test.ydk [--train-hands N --train-iterations K --hands H
		//   --iterations I --seed S --save policy.json --load policy.json]
		// Learns a move policy from deep searches of the training decks, then searches the test
		// deck's hands at a small budget with and without it.
		if(a.pos.size() < 3)
			return usage();
		Policy policy(db);
		if(a.has("load")) {
			std::ifstream f(a.get("load", ""));
			std::stringstream ss;
			ss << f.rdbuf();
			if(!policy.from_json(ss.str())) {
				std::fprintf(stderr, "can't read %s\n", a.get("load", "").c_str());
				return 1;
			}
		}
		int train_hands = std::stoi(a.get("train-hands", "16"));
		int train_iters = std::stoi(a.get("train-iterations", "1500"));
		std::vector<PolicyExample> examples;
		std::string list = a.pos[1];
		for(size_t at = 0; at <= list.size();) {
			size_t comma = list.find(',', at);
			std::string path = list.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
			at = comma == std::string::npos ? list.size() + 1 : comma + 1;
			if(path.empty() || train_hands <= 0)
				continue;
			Deck d;
			if(!load_ydk(path, d, &err)) {
				std::fprintf(stderr, "%s\n", err.c_str());
				return 1;
			}
			auto ex = self_play_examples(db, scripts, d, policy, train_hands, train_iters, std::stoull(a.get("seed", "900")) + 17);
			std::printf("%s: %zu decisions from %d hands\n", path.c_str(), ex.size(), train_hands);
			examples.insert(examples.end(), ex.begin(), ex.end());
		}
		if(!examples.empty()) {
			auto [before, after] = policy.train(examples);
			std::printf("trained on %zu decisions: log-loss %.3f -> %.3f\n", examples.size(), before, after);
		}
		if(a.has("save")) {
			std::ofstream o(a.get("save", ""));
			o << policy.to_json();
		}
		Deck deck;
		if(!load_ydk(a.pos[2], deck, &err)) {
			std::fprintf(stderr, "%s\n", err.c_str());
			return 1;
		}
		auto shared = std::make_shared<Policy>(policy);
		int hands = std::stoi(a.get("hands", "10"));
		int iters = std::stoi(a.get("iterations", "300"));
		uint64_t seed = std::stoull(a.get("seed", "900"));
		Evaluator eval(db, deck, deck);
		eval.set_profile(0, generic_profile());
		eval.set_profile(1, generic_profile());
		double sum[2] = {0, 0};
		int wins = 0, ties = 0;
		for(int h = 0; h < hands; ++h) {
			Scenario sc;
			sc.decks[0] = sc.decks[1] = deck;
			sc.hand_known[0] = false;
			sc.hand_size[0] = 5;
			sc.hand_known[1] = true;
			sc.seed = seed + 100003 + h * 7919;  // not the training hands
			Searcher searcher(db, scripts, eval, declare_pool(sc));
			RootState root{make_setup(sc, 0), {}};
			double r[2];
			for(int g = 0; g < 2; ++g) {
				SearchConfig cfg;
				cfg.iterations = iters;
				cfg.seconds = 120;
				cfg.horizon_turns = 1;
				if(g)
					cfg.policy = shared;
				auto out = searcher.run({root}, 0, cfg);
				r[g] = 0;
				for(auto& m : out.my_moves)
					for(auto& t : m.best)
						r[g] = std::max(r[g], t.reward);
				sum[g] += r[g];
			}
			std::printf("hand %2d: rules %.3f  learned %.3f\n", h, r[0], r[1]);
			wins += r[1] > r[0] + 0.005;
			ties += std::abs(r[1] - r[0]) <= 0.005;
		}
		std::printf("average: rules %.3f  learned %.3f; learned better on %d, equal %d, worse %d of %d\n", sum[0] / hands,
		            sum[1] / hands, wins, ties, hands - wins - ties, hands);
		return 0;
	}
	if(cmd == "pieces-bench") {
		// pieces-bench deck.ydk reference.json [--hands N --iterations K --seed S]
		// Searches random hands going first with and without the reference's combo pieces.
		if(a.pos.size() < 3)
			return usage();
		Deck deck;
		if(!load_ydk(a.pos[1], deck, &err)) {
			std::fprintf(stderr, "%s\n", err.c_str());
			return 1;
		}
		std::ifstream f(a.pos[2]);
		std::stringstream ss;
		ss << f.rdbuf();
		auto ref = json::Value::parse(ss.str());
		auto lib = parse_library(db, ref["library"]);
		auto guide = std::make_shared<PieceGuide>(lib, &db);
		std::printf("%zu pieces\n", guide->size());
		int hands = std::stoi(a.get("hands", "10"));
		int iters = std::stoi(a.get("iterations", "400"));
		uint64_t seed = std::stoull(a.get("seed", "500"));
		Evaluator eval(db, deck, deck);
		eval.set_profile(0, generic_profile());
		eval.set_profile(1, generic_profile());
		double sum[2] = {0, 0};
		int wins = 0, ties = 0;
		for(int h = 0; h < hands; ++h) {
			Scenario sc;
			sc.decks[0] = sc.decks[1] = deck;
			sc.hand_known[0] = false;
			sc.hand_size[0] = 5;
			sc.hand_known[1] = true;
			sc.seed = seed + h * 7919;
			Searcher searcher(db, scripts, eval, declare_pool(sc));
			RootState root{make_setup(sc, 0), {}};
			double r[2];
			for(int g = 0; g < 2; ++g) {
				SearchConfig cfg;
				cfg.iterations = iters;
				cfg.seconds = 120;
				cfg.horizon_turns = 1;
				if(g) {
					cfg.guide = guide;
					cfg.guided_share = std::stod(a.get("share", "0.7"));
				}
				auto out = searcher.run({root}, 0, cfg);
				r[g] = 0;
				for(auto& m : out.my_moves)
					for(auto& t : m.best)
						r[g] = std::max(r[g], t.reward);
				sum[g] += r[g];
			}
			Duel d(db, scripts);
			d.replay(root.setup, {});
			auto res = resources_of(db, d.board(), 0);
			std::printf("hand %2d: plain %.3f  pieces %.3f  (%zu playable)\n", h, r[0], r[1], guide->playable(res).size());
			wins += r[1] > r[0] + 0.005;
			ties += std::abs(r[1] - r[0]) <= 0.005;
		}
		std::printf("average: plain %.3f  pieces %.3f; pieces better on %d, equal %d, worse %d of %d\n", sum[0] / hands,
		            sum[1] / hands, wins, ties, hands - wins - ties, hands);
		return 0;
	}
	if(cmd == "proxy")
		return cmd_proxy(db, a);
	if(cmd == "learn") {
		// A deck's own learning, as in the app (learn.h): against the given decks, else the format's.
		if(a.pos.size() < 2)
			return usage();
		std::string req = "{\"task\":\"learn\",\"deck\":" + ydk_json(a.pos[1]) + ",\"name\":" + json::quote(a.pos[1]) +
		                  ",\"dir\":" + json::quote(a.get("dir", "learn")) + ",\"minutes\":" + a.get("minutes", "10") +
		                  ",\"iterations\":" + a.get("iterations", "200") + ",\"turns\":" + a.get("turns", "12") + ",\"opponents\":[";
		for(size_t i = 2; i < a.pos.size(); ++i)
			req += (i > 2 ? "," : "") + ydk_json(a.pos[i]).insert(1, "\"name\":" + json::quote(a.pos[i]) + ",");
		req += "]}";
		Engine engine(a.get("data", "data"), a.get("scripts", "third_party/CardScripts"));
		std::atomic<bool> done{false};
		std::thread watch([&] {
			std::string last;
			while(!done) {
				auto p = engine.progress();
				if(p.phase != last && p.phase != "idle") {
					std::printf("[%d/%ds] %s\n", p.done, p.total, p.phase.c_str());
					std::fflush(stdout);
					last = p.phase;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(500));
			}
		});
		std::string out = engine.analyze(req);
		done = true;
		watch.join();
		std::printf("%s\n", out.c_str());
		return 0;
	}
	if(cmd == "train-net") {
		// The value network trained in the engine (nettrain.h), the same way as tools/ml/train.py.
		std::vector<NetSample> samples;
		for(size_t i = 1; i < a.pos.size(); ++i) {
			std::ifstream in(a.pos[i]);
			std::string line;
			NetSample s;
			while(std::getline(in, line))
				if(parse_net_sample(line, s))
					samples.push_back(std::move(s));
		}
		std::string init;
		if(a.has("init")) {
			std::ifstream f(a.get("init", ""));
			std::stringstream ss;
			ss << f.rdbuf();
			init = ss.str();
		}
		NetTrainConfig cfg;
		cfg.epochs = std::stoi(a.get("epochs", "60"));
		cfg.seed = std::stoull(a.get("seed", "1"));
		cfg.lambda = std::stod(a.get("lambda", "0.95"));
		auto t0 = std::chrono::steady_clock::now();
		auto r = train_value_net(samples, init, cfg, a.get("id", ""));
		if(!r.ok) {
			std::fprintf(stderr, "%s\n", r.error.c_str());
			return 1;
		}
		std::ofstream(a.get("out", "value_net.json")) << r.net_json;
		std::printf("%s\n%.1fs\n", r.report_json().c_str(), std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
		return 0;
	}
	if(cmd == "unit")
		return run_unit(db);  // exact checks on positions built by hand (engine/cli/unit.cpp)
	if(cmd == "boardreplay") {
		// A real end board (end_boards.jsonl line, "kind":"board") as a replay with no answers
		// yet: player 0 to play turn 2 against it (attacks allowed). For `simreplay --bot` tests.
		if(a.pos.size() < 2 || !a.has("out"))
			return usage();
		auto boards = load_end_boards(a.pos[1]);
		const size_t n = std::stoul(a.get("line", "0"));
		if(n >= boards.size()) {
			std::fprintf(stderr, "no board %zu (%zu read)\n", n, boards.size());
			return 1;
		}
		LiveDuel live(db, scripts, boards[n], DUEL_MODE_MR5 | DUEL_ATTACK_FIRST_TURN);
		if(!live.ok()) {
			std::fprintf(stderr, "%s\n", live.error().c_str());
			return 1;
		}
		std::ofstream o(a.get("out", ""));
		o << "{\"setup\":" << live.setup_json() << ",\"responses\":[]}\n";
		return 0;
	}
	if(cmd == "humanplay") {
		// A duel where player 0 answers like the app's person would from the state JSON alone:
		// a random action, and every Card / Tribute / Sum selection picked card by card ("pick").
		// Checks that each card action says where its card is. Bots play player 1.
		if(a.pos.size() < 3)
			return usage();
		Engine engine(a.get("data", "data"), a.get("scripts", "third_party/CardScripts"));
		const std::string req = "{\"decks\":[" + ydk_json(a.pos[1]) + "," + ydk_json(a.pos[2]) + "],\"human\":0,\"seed\":" +
		                        a.get("seed", "3") + "}";
		std::string err;
		std::unique_ptr<LiveDuel> live(engine.create_live(req, err));
		if(!live) {
			std::fprintf(stderr, "%s\n", err.c_str());
			return 1;
		}
		std::mt19937 rng(static_cast<unsigned>(std::stoul(a.get("seed", "3"))));
		int human = 0, picks = 0, placed = 0, unplaced = 0, zones = 0, positions = 0, steps = 0;
		const int turns = std::stoi(a.get("turns", "6"));
		while(steps++ < 3000) {
			const json::Value st = json::Value::parse(live->state_json());
			const json::Value& d = st["decision"];
			if(!d.is_object() || st["turn"].integer(0) > turns)
				break;
			if(d["player"].integer(0) != 0) {
				if(live->bot_move(BotLevel::Easy).empty())
					break;
				continue;
			}
			++human;
			const auto& opts = d["options"].items();
			if(std::getenv("YGOE_HP_DEBUG")) {
				std::printf("T%d %s: %s (%zu options%s)\n", static_cast<int>(st["turn"].integer(0)), d["type"].str().c_str(),
				            d["prompt"].str().c_str(), opts.size(), d["pick"].is_object() ? ", pick" : "");
				for(const auto& o : opts)
					std::printf("   %s [%s]\n", o["label"].str().c_str(), o["kind"].str().c_str());
			}
			for(const auto& o : opts) {
				const std::string k = o["kind"].str();
				if(k == "summon" || k == "spsummon" || k == "mset" || k == "sset" || k == "activate" || k == "attack" || k == "reposition")
					(o["place"].is_object() ? placed : unplaced)++;
				zones += o["zone"].is_object() ? 1 : 0;
				positions += o["pos"].type() == json::Value::Number ? 1 : 0;
			}
			if(d["pick"].is_object()) {
				// pick cards in a random order until the selection is legal
				const size_t n = d["pick"]["cards"].size();
				std::vector<size_t> order(n);
				for(size_t i = 0; i < n; ++i)
					order[i] = i;
				std::shuffle(order.begin(), order.end(), rng);
				bool done = false;
				for(int attempt = 0; attempt < 4 && !done; ++attempt) {
					live->respond(LiveDuel::kPickClear);
					for(size_t i : order) {
						live->respond(LiveDuel::kPickToggle + i);
						const json::Value s2 = json::Value::parse(live->state_json());
						if(s2["decision"]["pick"]["ready"].boolean() && live->respond(LiveDuel::kPickConfirm)) {
							done = true;
							++picks;
							break;
						}
					}
					std::shuffle(order.begin(), order.end(), rng);
				}
				if(done)
					continue;
			}
			// a random option, preferring actions over passing
			std::vector<size_t> act;
			for(size_t i = 0; i < opts.size(); ++i)
				if(opts[i]["kind"].str() != "pass" && opts[i]["kind"].str() != "end")
					act.push_back(i);
			size_t pickix = act.empty() ? 0 : act[rng() % act.size()];
			if(!live->respond(pickix) && !live->respond(0))
				break;
		}
		std::printf("human decisions %d, picked card by card %d, card actions with a place %d without %d, zones %d, positions %d\n",
		            human, picks, placed, unplaced, zones, positions);
		return unplaced == 0 && human > 0 ? 0 : 1;
	}
	if(cmd == "simreplay") {
		// A duel saved from the app's simulator: rebuilt in the rules core, its log printed (up to
		// answer --at N), then where it stands.
		if(a.pos.size() < 2)
			return usage();
		std::ifstream f(a.pos[1]);
		std::stringstream ss;
		ss << f.rdbuf();
		auto v = json::Value::parse(ss.str(), &err);
		DuelSetup setup;
		if(!err.empty() || !setup_from_json(v["setup"], setup, &err)) {
			std::fprintf(stderr, "%s\n", err.empty() ? "not a replay" : err.c_str());
			return 1;
		}
		std::vector<ReplayStep> responses;  // answers, and (a YGO Omega replay) Deck-top steps
		if(!replay_steps_from_json(v["responses"], responses, &err)) {
			std::fprintf(stderr, "%s\n", err.c_str());
			return 1;
		}
		size_t at = std::min(responses.size(), static_cast<size_t>(std::stoul(a.get("at", std::to_string(responses.size())))));
		if(a.has("bot")) {
			// What the bot would answer at decision `at` (and on, for --moves N), YGOE_BOT_DEBUG for its search.
			LiveDuel live(db, scripts, setup, responses, at);
			if(!live.ok()) {
				std::fprintf(stderr, "%s\n", live.error().c_str());
				return 1;
			}
			const std::string lv = a.get("bot", "strong");
			const BotLevel level = lv == "easy" ? BotLevel::Easy : lv == "normal" ? BotLevel::Normal : BotLevel::Strong;
			if(a.has("iterations"))
				live.set_iterations(std::stoi(a.get("iterations", "0")));
			if(a.has("lib")) {  // combo pieces for both bots (the app's app-pieces.json)
				std::ifstream lf(a.get("lib", ""));
				std::stringstream ls;
				ls << lf.rdbuf();
				auto lv2 = json::Value::parse(ls.str());
				auto g = std::make_shared<PieceGuide>(parse_library(db, lv2.is_array() ? lv2 : lv2["library"]), &db);
				live.set_guide(0, g);
				live.set_guide(1, g);
			}
			live.state_json();  // the log so far
			// --force "label prefix": answer that first (what the bot does after it)
			if(a.has("force")) {
				const std::string want = a.get("force", "");
				const Decision& fd = live.duel().decision();
				size_t at2 = fd.options.size();
				for(size_t k = 0; k < fd.options.size() && at2 == fd.options.size(); ++k)
					if(fd.options[k].label.rfind(want, 0) == 0)
						at2 = k;
				if(at2 == fd.options.size() || !live.respond(at2)) {
					std::fprintf(stderr, "no option '%s' here\n", want.c_str());
					return 1;
				}
				std::printf("  > forced: %s\n", want.c_str());
			}
			int moves = std::stoi(a.get("moves", "1"));
			for(int m = 0; m < moves && !live.duel().ended(); ++m) {
				const Decision& dec = live.duel().decision();
				const uint8_t p = dec.player;
				const std::string type = decision_name(dec.type);
				std::string label = live.bot_move(level);
				if(label.empty())
					break;
				std::printf("  > P%d %s: %s\n", p, type.c_str(), label.c_str());
				auto v = json::Value::parse(live.state_json());
				for(auto& line : v["log"].items())
					std::printf("%s\n", line.str().c_str());
				std::fflush(stdout);
				if(a.has("turn-end") && live.duel().turn() != static_cast<uint32_t>(std::stoul(a.get("turn-end", "0"))))
					break;
			}
			if(a.has("eval")) {  // the board as the evaluator sees it, for player --eval, the other player next
				const uint8_t ep = static_cast<uint8_t>(std::stoi(a.get("eval", "0")));
				const Board eb = live.duel().board();
				auto e = live.evaluator().evaluate(eb, ep, static_cast<uint8_t>(1 - ep), false, -1, true);
				std::printf("eval P%d: score %.3f raw %.2f\n", ep, e.score, e.raw);
				for(const auto& n : e.notes)
					std::printf("   P%d %s (%s): %s %.2f\n", n.player, db.name(n.code).c_str(), n.where.c_str(), n.what.c_str(), n.value);
			}
			return 0;
		}
		Duel d(db, scripts);
		d.enable_log(true);
		auto flush = [&] {
			for(auto& line : d.take_log())
				std::printf("%s\n", line.c_str());
			d.take_log_players();
		};
		if(!d.start(setup, &err)) {
			std::fprintf(stderr, "%s\n", err.c_str());
			return 1;
		}
		flush();
		for(size_t i = 0; i < at; ++i) {
			if(responses[i].top) {
				d.set_deck_top(responses[i].player, responses[i].codes);
				continue;
			}
			const Decision& dec = d.decision();
			std::string label;
			for(const auto& o : dec.options)
				if(o.response == responses[i].answer)
					label = o.label;
			std::string placing;  // a zone choice: the card it places (the rules core's hint)
			if(dec.type == DecisionType::Place && dec.hint > 1000 && db.get(static_cast<uint32_t>(dec.hint)))
				placing = " [" + db.name(static_cast<uint32_t>(dec.hint)) + "]";
			std::printf("  > [%zu] P%d: %s%s\n", i, dec.player, label.empty() ? "(answer)" : label.c_str(), placing.c_str());
			if(!d.respond(responses[i].answer)) {
				std::fprintf(stderr, "answer %zu rejected: the engine plays this duel differently now\n", i);
				return 1;
			}
			flush();
		}
		auto b = d.board();
		std::printf("\nafter %zu of %zu answers: turn %u, LP %d / %d%s\n", at, responses.size(), d.turn(), b.lp[0], b.lp[1],
		            d.ended() ? (", winner P" + std::to_string(d.winner())).c_str() : "");
		for(const auto& c : d.chain()) {
			std::printf("  chain: P%d %s", c.con, db.name(c.code).c_str());
			for(const auto& k : c.picks)
				std::printf(" -> %s%s", k.target ? "" : "(picks) ", db.name(k.code).c_str());
			std::printf("\n");
		}
		if(!d.ended()) {
			std::printf("  next: P%d %s%s (%zu options)\n", d.decision().player, decision_name(d.decision().type),
			            d.decision().minor ? ", minor" : "", d.decision().options.size());
			if(a.has("options"))
				for(const auto& o : d.decision().options)
					std::printf("    %s\n", o.label.c_str());
		}
		return 0;
	}
	if(cmd == "duel") {
		if(a.pos.size() < 3)
			return usage();
		Deck d0, d1;
		if(!load_ydk(a.pos[1], d0, &err) || !load_ydk(a.pos[2], d1, &err)) {
			std::fprintf(stderr, "%s\n", err.c_str());
			return 1;
		}
		auto level = [&](const std::string& k) {
			std::string v = a.get(k, "normal");
			return v == "easy" ? BotLevel::Easy : v == "strong" ? BotLevel::Strong : BotLevel::Normal;
		};
		BotLevel lv[2] = {level("bot0"), level("bot1")};
		LiveDuel live(db, scripts, d0, d1, std::stoull(a.get("seed", "1")));
		if(!live.ok()) {
			std::fprintf(stderr, "%s\n", live.error().c_str());
			return 1;
		}
		for(int p = 0; p < 2; ++p) {
			std::string path = a.get("lib" + std::to_string(p), "");
			if(path.empty())
				continue;
			std::ifstream lf(path);
			std::stringstream ls;
			ls << lf.rdbuf();
			auto v = json::Value::parse(ls.str());
			live.set_guide(p, std::make_shared<PieceGuide>(parse_library(db, v.is_array() ? v : v["library"]), &db));
		}
		// --book0 / --book1 book.json: the opening book (book.h)
		for(int p = 0; p < 2; ++p) {
			const std::string path = a.get("book" + std::to_string(p), "");
			if(path.empty())
				continue;
			std::ifstream bf(path);
			std::stringstream bs;
			bs << bf.rdbuf();
			auto b = std::make_shared<OpeningBook>();
			if(b->parse(db, bs.str()))
				live.set_book(p, b);
		}
		// --policy policy.json: the move policy (the nightly one: data/policy.json), like the app's bots
		if(a.has("policy")) {
			auto q = std::make_shared<Policy>(db);
			std::ifstream pf(a.get("policy", ""));
			std::stringstream ps;
			ps << pf.rdbuf();
			if(q->from_json(ps.str()) && q->trained())
				live.set_policy(q);
		}
		uint32_t max_turns = static_cast<uint32_t>(std::stoi(a.get("turns", "4")));
		std::vector<std::string> full_log;  // (for --save: the app's replay keeps the duel log)
		auto print_log = [&] {
			std::string st = live.state_json();
			auto v = json::Value::parse(st);
			for(auto& line : v["log"].items()) {
				std::printf("%s\n", line.str().c_str());
				full_log.push_back(line.str());
			}
		};
		print_log();
		int moves = 0;
		auto t0 = std::chrono::steady_clock::now();
		while(!live.duel().ended() && live.duel().turn() <= max_turns) {
			uint8_t p = live.duel().decision().player;
			std::string label = live.bot_move(lv[p]);
			if(label.empty())
				break;
			++moves;
			std::printf("  > P%d: %s\n", p, label.c_str());
			print_log();
		}
		double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		if(a.has("save")) {
			std::ofstream out(a.get("save", ""));
			// the app's duel replay (AppViewModel.saveDuelReplay): names (--name0/--name1, else the
			// deck files), the bots' levels, the end (turn, Life Points, winner) and the duel's log
			auto b = live.duel().board();
			auto stem = [](const std::string& f) {
				std::string s = f.substr(f.find_last_of("/\\") + 1);
				return s.substr(0, s.rfind('.'));
			};
			const std::string names[2] = {a.get("name0", stem(a.pos[1])), a.get("name1", stem(a.pos[2]))};
			auto level_name = [](BotLevel l) { return l == BotLevel::Strong ? "STRONG" : l == BotLevel::Easy ? "EASY" : "NORMAL"; };
			out << "{\"format\":\"ygo-sandbox-replay\",\"version\":1,\"app\":\"ygoe-cli\",\"engine\":" << "\"ygoe-cli\""
			    << ",\"mode\":\"BOT_VS_BOT\",\"names\":[" << json::quote(names[0]) << "," << json::quote(names[1]) << "],\"levels\":[\""
			    << level_name(lv[0]) << "\",\"" << level_name(lv[1]) << "\"],\"human\":-1,\"bottom\":0,\"turn\":" << live.duel().turn()
			    << ",\"phase\":\"\",\"lp\":[" << b.lp[0] << "," << b.lp[1] << "],\"winner\":"
			    << (live.duel().ended() ? static_cast<int>(live.duel().winner()) : -1) << ",\"setup\":" << live.setup_json() << ",\"responses\":[";
			for(size_t i = 0; i < live.history().size(); ++i)
				out << (i ? "," : "") << "\"" << hex(live.history()[i]) << "\"";
			out << "],\"log\":[";
			for(size_t i = 0; i < full_log.size(); ++i) {
				std::string l = full_log[i];
				for(int p = 0; p < 2; ++p)
					for(size_t at; (at = l.find("[P" + std::to_string(p) + "]")) != std::string::npos;)
						l.replace(at, 4, names[p]);
				out << (i ? "," : "") << json::quote(l);
			}
			out << "]}\n";
		}
		auto b = live.duel().board();
		std::printf("\n%d bot decisions in %.1fs; LP %d / %d; %s\n", moves, secs, b.lp[0], b.lp[1],
		            live.duel().ended() ? ("winner P" + std::to_string(live.duel().winner())).c_str() : "not finished");
		return 0;
	}
	return usage();
}
