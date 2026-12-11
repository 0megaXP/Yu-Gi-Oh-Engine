#include "book.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <locale>
#include <map>
#include <set>
#include <sstream>

#include "evaluate.h"
#include "guess.h"
#include "json.h"

namespace ygoe {

namespace {

bool subset_of(const std::vector<uint32_t>& small, const std::vector<uint32_t>& big) {
	// both sorted, copies counted
	return std::includes(big.begin(), big.end(), small.begin(), small.end());
}

std::string num(double v) {
	char b[32];
	std::snprintf(b, sizeof b, "%.4f", v);
	return b;
}

std::string step_json(const CardDB& db, const Step& s) {
	std::string o = "{\"p\":" + std::to_string(s.player) + ",\"t\":" + std::to_string(static_cast<int>(s.type)) +
	                ",\"k\":" + std::to_string(static_cast<int>(s.kind)) + ",\"l\":" + json::quote(s.label);
	if(s.minor)
		o += ",\"m\":1";
	if(s.answer)
		o += ",\"a\":1";
	if(s.code)
		o += ",\"c\":" + std::to_string(db.official_id(s.code));
	if(s.loc)
		o += ",\"o\":" + std::to_string(s.loc);
	if(s.hint)
		o += ",\"h\":" + std::to_string(s.hint);
	return o + "}";
}

Step step_from(const CardDB& db, const json::Value& v) {
	Step s;
	s.player = static_cast<uint8_t>(v["p"].integer(0));
	s.type = static_cast<DecisionType>(v["t"].integer(0));
	s.kind = static_cast<OptKind>(v["k"].integer(static_cast<int>(OptKind::Choose)));
	s.label = v["l"].str();
	s.minor = v["m"].integer(0) != 0;
	s.answer = v["a"].integer(0) != 0;
	if(v.has("c"))
		s.code = db.script_id(static_cast<uint32_t>(v["c"].integer(0)));
	s.loc = static_cast<uint8_t>(v["o"].integer(0));
	s.hint = static_cast<uint64_t>(v["h"].integer(0));
	return s;
}

std::string steps_json(const CardDB& db, const std::vector<Step>& steps) {
	std::string o = "[";
	for(size_t i = 0; i < steps.size(); ++i)
		o += (i ? "," : "") + step_json(db, steps[i]);
	return o + "]";
}

std::string ids_json(const CardDB& db, const std::vector<uint32_t>& ids) {
	std::string o = "[";
	for(size_t i = 0; i < ids.size(); ++i)
		o += (i ? "," : "") + std::to_string(db.official_id(ids[i]));
	return o + "]";
}

std::vector<uint32_t> ids_from(const CardDB& db, const json::Value& v) {
	std::vector<uint32_t> out;
	for(const auto& x : v.items())
		out.push_back(db.script_id(static_cast<uint32_t>(x.integer(0))));
	return out;
}

int today() {
	return static_cast<int>(std::chrono::duration_cast<std::chrono::hours>(std::chrono::system_clock::now().time_since_epoch()).count() / 24);
}

}  // namespace

bool OpeningBook::parse(const CardDB& db, const std::string& text, std::string* err) {
	const json::Value v = json::Value::parse(text, err);
	if(!v.is_object())
		return false;
	deck = v["deck"].str();
	version = static_cast<int>(v["v"].integer(1));
	cards = v["cards"].str();
	entries.clear();
	for(const auto& e : v["entries"].items()) {
		BookEntry be;
		be.key = ids_from(db, e["key"]);
		std::sort(be.key.begin(), be.key.end());
		be.filler = ids_from(db, e["filler"]);
		be.day = static_cast<int>(e["day"].integer(0));
		be.builds = static_cast<int>(e["builds"].integer(1));
		be.seconds = e["seconds"].num(0);
		be.built = e["built"].str();
		for(const auto& l : e["lines"].items()) {
			BookLine bl;
			bl.first = l["first"].str();
			bl.clean = l["clean"].num(0);
			bl.held = l["held"].num(0);
			bl.builds = static_cast<int>(l["builds"].integer(1));
			bl.wins = static_cast<int>(l["wins"].integer(0));
			bl.held_sum = l["held_sum"].num(bl.held * bl.builds);
			bl.clean_sum = l["clean_sum"].num(bl.clean * bl.builds);
			for(const auto& s : l["steps"].items())
				bl.steps.push_back(step_from(db, s));
			for(const auto& h : l["hits"].items()) {
				BookHit bh;
				bh.code = db.script_id(static_cast<uint32_t>(h["card"].integer(0)));
				bh.chance = h["chance"].num(0);
				bh.damage = h["damage"].num(0);
				bh.where = h["where"].str();
				bh.at = static_cast<size_t>(h["at"].integer(0));
				for(const auto& s : h["reply"].items())
					bh.reply.push_back(step_from(db, s));
				bl.hits.push_back(std::move(bh));
			}
			be.lines.push_back(std::move(bl));
		}
		entries.push_back(std::move(be));
	}
	return true;
}

std::string OpeningBook::to_json(const CardDB& db) const {
	std::ostringstream o;
	o.imbue(std::locale::classic());
	o << "{\"deck\":" << json::quote(deck) << ",\"v\":" << version << ",\"cards\":" << json::quote(cards) << ",\"entries\":[";
	for(size_t i = 0; i < entries.size(); ++i) {
		const BookEntry& e = entries[i];
		o << (i ? ",\n" : "\n") << "{\"key\":" << ids_json(db, e.key) << ",\"filler\":" << ids_json(db, e.filler) << ",\"day\":" << e.day << ",\"builds\":" << e.builds << ",\"settled\":" << (book_settled(e) ? 1 : 0)
		  << ",\"seconds\":" << num(e.seconds) << ",\"built\":" << json::quote(e.built) << ",\"lines\":[";
		for(size_t j = 0; j < e.lines.size(); ++j) {
			const BookLine& l = e.lines[j];
			o << (j ? "," : "") << "{\"first\":" << json::quote(l.first) << ",\"clean\":" << num(l.clean) << ",\"held\":" << num(l.held)
			  << ",\"builds\":" << l.builds << ",\"wins\":" << l.wins << ",\"held_sum\":" << num(l.held_sum)
			  << ",\"clean_sum\":" << num(l.clean_sum) << ",\"steps\":" << steps_json(db, l.steps) << ",\"hits\":[";
			for(size_t k = 0; k < l.hits.size(); ++k) {
				const BookHit& h = l.hits[k];
				o << (k ? "," : "") << "{\"card\":" << db.official_id(h.code) << ",\"chance\":" << num(h.chance) << ",\"damage\":" << num(h.damage)
				  << ",\"where\":" << json::quote(h.where) << ",\"at\":" << h.at << ",\"reply\":" << steps_json(db, h.reply) << "}";
			}
			o << "]}";
		}
		o << "]}";
	}
	o << "\n]}\n";
	return o.str();
}

void OpeningBook::put(BookEntry e) {
	std::sort(e.key.begin(), e.key.end());
	for(auto& x : entries)
		if(x.key == e.key) {
			x = std::move(e);
			return;
		}
	entries.push_back(std::move(e));
}

bool BookLine::plays() const {
	for(const auto& st : steps)
		if(st.player == 0 && !st.minor && !step_pass(st) &&
		   (st.kind == OptKind::Summon || st.kind == OptKind::SpSummon || st.kind == OptKind::MSet || st.kind == OptKind::SSet ||
		    st.kind == OptKind::Activate))
			return true;
	return false;
}

std::vector<Step> book_steps_for(const std::vector<Step>& steps, uint8_t player) {
	std::vector<Step> out = steps;
	if(player != 0)
		for(auto& st : out)
			st.player = static_cast<uint8_t>(1 - st.player);
	return out;
}

bool book_settled(const BookEntry& e) {
	if(e.lines.empty() || e.builds < 2)
		return false;
	const BookLine& top = e.lines.front();
	if(top.wins >= 3)
		return true;
	// After 5 builds, the best on average, if it was found in half of them at least (10 Dec: Angelechy
	// Problem + Strategy Score settled on a pass found in 1 build of 5); after 8, the best anyway.
	if(e.builds >= 8 || (e.builds >= 5 && top.builds * 2 >= e.builds))
		return true;
	if(top.builds < 2)
		return false;
	for(size_t i = 1; i < e.lines.size(); ++i)
		if(e.lines[i].mean_held() > top.mean_held() - 0.05)
			return false;
	return true;
}

bool book_line_before(const BookLine& x, const BookLine& y, int n) {
	// (a first play judged once doesn't outrank one judged more often by luck alone; from 3 builds,
	// one found in fewer than half of them comes after those found in more)
	const bool fx = n < 3 || x.builds * 2 >= n, fy = n < 3 || y.builds * 2 >= n;
	if(fx != fy)
		return fx;
	const double px = x.mean_held() - (x.builds < 2 ? 0.03 : 0), py = y.mean_held() - (y.builds < 2 ? 0.03 : 0);
	return px > py;
}

std::string book_label(const CardDB& db, const std::vector<uint32_t>& key, const std::vector<Step>& steps, const std::string& label) {
	auto in_key = [&](uint32_t code) {
		return code && std::find(key.begin(), key.end(), db.script_id(code)) != key.end();
	};
	bool first = true;
	for(const auto& st : steps) {
		if(st.player != 0 || st.minor || step_pass(st))
			continue;
		if(st.type != DecisionType::Idle && st.type != DecisionType::Chain && st.type != DecisionType::Battle &&
		   st.type != DecisionType::EffectYesNo)
			continue;
		if(first && (!st.code || in_key(st.code) || st.label != label))
			return label;  // (opens with a card of the key, or isn't a card's play: the name stands)
		first = false;
		if(in_key(st.code))
			return st.label;
	}
	return label;
}

bool book_relabel(const CardDB& db, BookEntry& e) {
	bool changed = false;
	std::vector<std::vector<BookLine>> groups;
	for(auto& l : e.lines) {
		const std::string name = book_label(db, e.key, l.steps, l.first);
		changed |= name != l.first;
		l.first = name;
		auto it = std::find_if(groups.begin(), groups.end(), [&](const std::vector<BookLine>& g) { return g.front().first == name; });
		if(it == groups.end())
			groups.push_back({std::move(l)});
		else
			it->push_back(std::move(l));
	}
	std::vector<BookLine> out;
	for(auto& g : groups) {
		if(g.size() == 1) {
			out.push_back(std::move(g.front()));
			continue;
		}
		// The same opening more than once (with a filler body, without): judged in the same builds, so
		// not added up. Its score: the best of those judged in half its builds at least (one build's
		// lucky score doesn't stand for it); its line: the best one; its wins: all of theirs.
		changed = true;
		int builds = 0, wins = 0;
		for(const auto& l : g) {
			builds = std::max(builds, l.builds);
			wins += l.wins;
		}
		const BookLine* score = nullptr;
		const BookLine* line = nullptr;
		for(const auto& l : g) {
			if(l.builds * 2 >= builds && (!score || l.mean_held() > score->mean_held()))
				score = &l;
			if(!line || l.held > line->held)
				line = &l;
		}
		BookLine m = *line;
		m.builds = builds;
		m.wins = std::min(wins, builds);
		m.held_sum = score->mean_held() * builds;
		m.clean_sum = score->mean_clean() * builds;
		out.push_back(std::move(m));
	}
	if(changed) {
		const int n = e.builds;
		std::stable_sort(out.begin(), out.end(), [n](const BookLine& x, const BookLine& y) { return book_line_before(x, y, n); });
	}
	e.lines = std::move(out);
	return changed;
}

bool book_uses_filler_trap(const CardDB& db, const Evaluator& ev, const std::vector<uint32_t>& key, const std::vector<Step>& steps) {
	for(const auto& st : steps) {
		if(st.player != 0 || st.minor || step_pass(st) || st.kind != OptKind::Activate || !st.code || st.loc != 0x02 /* LOCATION_HAND */)
			continue;
		if(std::find(key.begin(), key.end(), db.script_id(st.code)) != key.end())
			continue;
		const CardRole& r = ev.role(0, st.code);
		if(r.hand_trap && !r.engine)
			return true;
	}
	return false;
}

std::string book_cards(const CardDB& db, const Deck& deck) {
	std::string out;
	for(const auto* part : {&deck.main, &deck.extra, &deck.side}) {
		std::vector<uint32_t> ids;
		for(uint32_t c : *part)
			ids.push_back(db.script_id(c));
		std::sort(ids.begin(), ids.end());
		for(uint32_t c : ids)
			out += std::to_string(c) + ",";
		out += "|";
	}
	return out;
}

size_t OpeningBook::settled() const {
	size_t n = 0;
	for(const auto& e : entries)
		n += book_settled(e);
	return n;
}

void OpeningBook::add_build(BookEntry b) {
	std::sort(b.key.begin(), b.key.end());
	for(size_t i = 0; i < b.lines.size(); ++i) {
		BookLine& l = b.lines[i];
		l.builds = 1;
		l.wins = i == 0 ? 1 : 0;
		l.held_sum = l.held;
		l.clean_sum = l.clean;
	}
	b.builds = 1;
	BookEntry* e = nullptr;
	for(auto& x : entries)
		if(x.key == b.key)
			e = &x;
	if(!e) {
		entries.push_back(std::move(b));
		return;
	}
	e->builds += 1;
	e->day = b.day;
	e->seconds = b.seconds;
	e->built = b.built;
	for(auto& nl : b.lines) {
		auto it = std::find_if(e->lines.begin(), e->lines.end(), [&](const BookLine& l) { return l.first == nl.first; });
		if(it == e->lines.end()) {
			e->lines.push_back(std::move(nl));
			continue;
		}
		it->builds += 1;
		it->wins += nl.wins;
		it->held_sum += nl.held;
		it->clean_sum += nl.clean;
		if(nl.held > it->held) {  // this build's line is the better one to play
			it->held = nl.held;
			it->clean = nl.clean;
			it->steps = std::move(nl.steps);
			it->hits = std::move(nl.hits);
		}
	}
	const int n = e->builds;
	std::stable_sort(e->lines.begin(), e->lines.end(), [n](const BookLine& x, const BookLine& y) { return book_line_before(x, y, n); });
	if(e->lines.size() > 5)
		e->lines.resize(5);
}

const BookEntry* OpeningBook::exact(const std::vector<uint32_t>& key) const {
	for(const auto& e : entries)
		if(e.key == key)
			return &e;
	return nullptr;
}

const BookEntry* OpeningBook::find(const std::vector<uint32_t>& hand_key, bool* is_exact, bool settled_only) const {
	if(is_exact)
		*is_exact = false;
	if(const BookEntry* e = exact(hand_key); e && (!settled_only || book_settled(*e))) {
		if(is_exact)
			*is_exact = true;
		return e;
	}
	const BookEntry* best = nullptr;
	for(const auto& e : entries) {
		if(e.key.empty() || e.lines.empty() || !subset_of(e.key, hand_key) || (settled_only && !book_settled(e)) ||
		   !e.lines.front().plays())
			continue;
		if(!best || e.key.size() > best->key.size() ||
		   (e.key.size() == best->key.size() && e.lines.front().mean_held() > best->lines.front().mean_held()))
			best = &e;
	}
	return best;
}

std::vector<uint32_t> engine_key(const CardDB& db, const Evaluator& ev, uint8_t player, const std::vector<uint32_t>& cards) {
	std::vector<uint32_t> key;
	for(uint32_t c : cards) {
		if(!c)
			continue;
		const CardRole& r = ev.role(player, c);
		if(r.engine)
			key.push_back(db.script_id(c));
	}
	std::sort(key.begin(), key.end());
	return key;
}

std::pair<double, double> HandKeys::coverage(const OpeningBook& book) const {
	if(sampled.empty())
		return {0, 0};
	int ex = 0, any = 0;
	for(const auto& k : sampled) {
		if(k.empty())
			continue;
		bool is_exact = false;
		if(book.find(k, &is_exact)) {
			++any;
			ex += is_exact;
		}
	}
	return {double(ex) / sampled.size(), double(any) / sampled.size()};
}

HandKeys opening_keys(const CardDB& db, const Evaluator& ev, const Deck& deck, int hand_size, int samples, uint64_t seed) {
	HandKeys hk;
	hk.samples = samples;
	std::mt19937_64 rng(seed);
	std::vector<uint32_t> main = deck.main;
	std::map<std::vector<uint32_t>, int> count;
	for(int i = 0; i < samples && main.size() >= static_cast<size_t>(hand_size); ++i) {
		std::shuffle(main.begin(), main.end(), rng);
		std::vector<uint32_t> hand(main.begin(), main.begin() + hand_size);
		auto k = engine_key(db, ev, 0, hand);
		hk.sampled.push_back(k);
		if(!k.empty())
			++count[k];
	}
	std::vector<HandKey> all;
	for(const auto& [k, n] : count)
		all.push_back({k, n, 0});
	for(auto& a : all)
		for(const auto& [k, n] : count)
			if(k.size() >= a.key.size() && subset_of(a.key, k))
				a.covers += n;
	std::vector<HandKey> small, big;
	for(auto& a : all)
		(a.key.size() <= 2 ? small : big).push_back(a);
	std::stable_sort(small.begin(), small.end(), [](const HandKey& a, const HandKey& b) { return a.covers > b.covers; });
	std::stable_sort(big.begin(), big.end(), [](const HandKey& a, const HandKey& b) { return a.exact > b.exact; });
	hk.keys = std::move(small);
	hk.keys.insert(hk.keys.end(), big.begin(), big.end());
	// the filler: the deck's hand traps, most copies first (other non-engine cards only if it has
	// too few hand traps to fill a hand)
	std::map<uint32_t, int> other;
	for(uint32_t c : deck.main)
		if(!ev.role(0, c).engine && ev.role(0, c).hand_trap)
			++other[db.script_id(c)];
	int traps = 0;
	for(const auto& [c, n] : other)
		traps += n;
	if(traps < 4)
		for(uint32_t c : deck.main)
			if(!ev.role(0, c).engine && !ev.role(0, c).hand_trap)
				++other[db.script_id(c)];
	std::vector<std::pair<int, uint32_t>> by;
	for(const auto& [c, n] : other)
		by.push_back({-n, c});
	std::sort(by.begin(), by.end());
	// different cards first (a hand of three Ash is no one's), then the second copies, and so on
	for(int round = 1; round <= 3; ++round)
		for(const auto& [n, c] : by)
			if(-n >= round)
				hk.filler.push_back(c);
	for(uint32_t c : deck.main)
		if(!ev.role(0, c).engine) {
			hk.nonengine.push_back(db.script_id(c));
			if(ev.role(0, c).hand_trap &&
			   std::find(hk.hand_traps.begin(), hk.hand_traps.end(), db.script_id(c)) == hk.hand_traps.end())
				hk.hand_traps.push_back(db.script_id(c));
		}
	return hk;
}

std::vector<uint32_t> draw_filler(const HandKeys& hk, size_t n, uint64_t seed) {
	std::vector<uint32_t> pool = hk.nonengine;
	if(pool.empty())
		pool = hk.filler;
	std::mt19937_64 rng(seed);
	std::shuffle(pool.begin(), pool.end(), rng);
	if(pool.size() > n)
		pool.resize(n);
	return pool;
}

BookEntry build_book_entry(const CardDB& db, ScriptCache& scripts, const Deck& deck, const std::vector<uint32_t>& key,
                           const std::vector<uint32_t>& filler, const SearchConfig& base, double seconds, uint64_t seed,
                           const std::function<void(const std::string&)>& log, const std::vector<uint32_t>& hand_traps,
                           const std::vector<std::vector<Step>>& known) {
	BookEntry entry;
	entry.key = key;
	std::sort(entry.key.begin(), entry.key.end());
	entry.day = today();
	entry.seconds = seconds;
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };

	// the hand: the key's cards, then the filler (5 in all)
	Scenario sc;
	sc.decks[0] = deck;
	sc.me = 0;
	sc.knowledge = Knowledge::Real;
	for(uint32_t c : entry.key)
		sc.hand[0].push_back(db.official_id(c));
	for(size_t i = 0; i < filler.size() && sc.hand[0].size() < 5; ++i) {
		entry.filler.push_back(filler[i]);
		sc.hand[0].push_back(db.official_id(filler[i]));
	}
	sc.hand_known[1] = false;
	sc.hand_size[1] = 5;
	// (make_setup below: the filler's hand traps aren't activated, DuelSetup::keep_in_hand)
	// their decks: the format's, by how often each is met
	std::vector<Deck> theirs;
	const auto lib = db.deck_library();
	// The same opponents for every build of a key (drawn from the key, not the build's seed): builds
	// then differ only by the searches' luck, and their scores compare.
	uint64_t kh = 1469598103934665603ull;
	for(uint32_t c : entry.key)
		kh = (kh ^ c) * 1099511628211ull;
	std::mt19937_64 rng(kh);
	sc.seed = kh;  // (their hands and Deck orders too)
	const int samples = 12;
	if(lib && !lib->empty()) {
		std::vector<double> w;
		for(const auto& d : lib->decks())
			w.push_back(d.weight);
		std::discrete_distribution<size_t> pick(w.begin(), w.end());
		for(int i = 0; i < samples; ++i) {
			const auto& d = lib->decks()[pick(rng)];
			Deck dk;
			dk.name = d.name;
			for(const auto& [sid, n] : d.main)
				for(int k = 0; k < n; ++k)
					dk.main.push_back(db.official_id(sid));
			theirs.push_back(std::move(dk));
		}
	} else {
		theirs.assign(samples, deck);  // no library: the mirror
	}
	std::vector<RootState> roots;
	for(int i = 0; i < samples; ++i) {
		Scenario s = sc;
		s.decks[1] = theirs[static_cast<size_t>(i)];
		DuelSetup setup = make_setup(s, static_cast<uint64_t>(i));
		DuelSetup::Keep keep;
		keep.player = 0;
		keep.activate_only = true;
		// (every code they go by: the script id, the official one, and the Deck's passcodes, alternate arts too)
		for(uint32_t c : entry.filler)
			if(std::find(entry.key.begin(), entry.key.end(), c) == entry.key.end() &&
			   std::find(hand_traps.begin(), hand_traps.end(), db.script_id(c)) != hand_traps.end()) {
				keep.codes.push_back(c);
				keep.codes.push_back(db.official_id(c));
				for(uint32_t m : deck.main)
					if(db.script_id(m) == db.script_id(c))
						keep.codes.push_back(m);
			}
		setup.keep_in_hand.push_back(std::move(keep));
		roots.push_back({std::move(setup), {}});
	}
	sc.decks[1] = theirs.front();
	Evaluator eval(db, sc.decks[0], sc.decks[1]);
	Searcher searcher(db, scripts, eval, declare_pool(sc));
	SearchConfig cfg = base;
	cfg.horizon_turns = 1;
	cfg.seed = seed;
	if(cfg.iterations < 100000)
		cfg.iterations = 100000;  // (time decides)

	// a search over the whole turn first, for lines to start from
	std::vector<Trajectory> seeds;
	{
		SearchConfig c = cfg;
		c.seconds = seconds * 0.15;
		auto out = searcher.run(roots, 0, c);
		for(const auto& m : out.my_moves)
			for(const auto& t : m.best)
				seeds.push_back(t);
		for(const auto& m : out.moves)
			for(const auto& t : m.best)
				seeds.push_back(t);
	}
	// the lines the book already has for this hand, replayed on this build's (a filler card a line
	// played and this hand lacks: a stand-in body, else the line is left out)
	for(const auto& steps : known) {
		Trajectory t;
		t.steps = steps;
		t.root = 0;
		if(searcher.replay_labels(roots[0], t, 0, 1, -1e9, true) && !t.steps.empty() && t.steps.size() == t.responses.size())
			seeds.push_back(std::move(t));
	}
	auto checks = searcher.check_openers(roots, 0, cfg, seeds, std::max(1.0, seconds - elapsed()), 4);
	if(checks.empty()) {
		// one way to start (or no hand trap anywhere): its line, planned
		auto starts = searcher.list_openers(roots[0], 0, cfg);
		// (not a line that starts by throwing away a hand trap of its own: see list_openers; nor one that
		// starts by answering the opponent)
		auto wasted = [&](const Trajectory& t) {
			if(bounced_back(t, 0) || set_then_activated(t, 0, db))
				return true;
			for(const auto& st : t.steps) {
				if(st.player != 0 || st.minor || step_pass(st))
					continue;
				// (a first play answering the opponent isn't an opener either: the book's lines have them
				// pass, and replayed so it lands in an empty window)
				if(st.answer)
					return true;
				return st.code && (st.kind == OptKind::Activate || st.kind == OptKind::MSet) && eval.role(0, st.code).hand_trap &&
				       !eval.role(0, st.code).engine;
			}
			return false;
		};
		// (a line opened by a Set only when none opens otherwise: Sets after the plays)
		auto set_first = [](const Trajectory& t) {
			for(const auto& st : t.steps)
				if(st.player == 0 && st.type == DecisionType::Idle && !st.minor && !step_pass(st))
					return st.kind == OptKind::SSet || st.kind == OptKind::MSet;
			return false;
		};
		const bool other = std::any_of(seeds.begin(), seeds.end(), [&](const Trajectory& t) {
			return first_action(t, 0) != "Pass" && !wasted(t) && !set_first(t);
		});
		Trajectory best;
		for(const auto& t : seeds)
			if(first_action(t, 0) != "Pass" && !wasted(t) && !(other && set_first(t)) && (best.steps.empty() || t.reward > best.reward))
				best = t;
		if(!starts.empty() || !best.steps.empty()) {
			Trajectory line = best.steps.empty() ? starts.front().prefix : best;
			const size_t keep = best.steps.empty() ? line.steps.size() : 0;
			line.root = 0;
			const Trajectory before = line;
			const bool planned = searcher.plan_opener(roots[0], line, keep, 0, cfg, std::max(1.0, seconds - elapsed()), 2);
			if(planned && wasted(line) && !before.steps.empty())
				line = before;  // (planning may start it with a wasted hand trap: the line as found)
			if(planned && !wasted(line)) {
				OpenerCheck oc;
				oc.label = first_action(line, 0);
				oc.line = line;
				oc.clean = oc.held = line.reward;
				checks.push_back(std::move(oc));
			}
		}
	}
	for(const auto& oc : checks) {
		if(entry.lines.size() >= 3)
			break;
		if(book_uses_filler_trap(db, eval, entry.key, oc.line.steps)) {
			if(log)
				log("   (a line activating the filler's hand trap left out: " + oc.label.substr(0, 60) + ")");
			continue;
		}
		BookLine bl;
		bl.first = book_label(db, entry.key, oc.line.steps, oc.label);
		if(std::any_of(entry.lines.begin(), entry.lines.end(), [&](const BookLine& o) { return o.first == bl.first; }))
			continue;  // (the same opening, named by the key's play: the better one is in already)
		bl.clean = oc.clean;
		bl.held = oc.held;
		bl.steps = oc.line.steps;
		if(oc.hits.empty())  // (check_openers keeps only `me`'s moves and passes: the single line too)
			bl.steps.erase(std::remove_if(bl.steps.begin(), bl.steps.end(),
			                              [](const Step& st) { return st.player != 0 && !is_pass_label(st.label); }),
			               bl.steps.end());
		for(const auto& h : oc.hits) {
			BookHit bh;
			bh.code = h.code;
			bh.chance = h.chance;
			bh.damage = h.damage;
			bh.where = h.where;
			bh.at = h.at;
			bh.reply = h.reply;
			bl.hits.push_back(std::move(bh));
		}
		entry.lines.push_back(std::move(bl));
	}
	if(log) {
		std::string k;
		for(uint32_t c : entry.key)
			k += (k.empty() ? "" : ", ") + db.name(c);
		char b[160];
		std::snprintf(b, sizeof b, " (%.0fs):", elapsed());
		std::string msg = "[" + k + "]" + b;
		for(const auto& l : entry.lines) {
			char s[64];
			std::snprintf(s, sizeof s, " %.3f held / %.3f clean ", l.held, l.clean);
			msg += s + l.first.substr(0, 60) + ";";
		}
		log(msg);
	}
	return entry;
}

}  // namespace ygoe
