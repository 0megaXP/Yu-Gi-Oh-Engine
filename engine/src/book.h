// The opening book: each deck's best going-first lines for its opening hands, worked out ahead of
// time with minutes per hand (in the Learn runs), and looked up by the bots and the app.
//
// Planning a whole combo in the few seconds a bot has isn't steady enough to choose between first
// plays (8 Dec: the same first play, planned four times with 8 s each on GitHub's 4-core runner,
// scored anywhere in a 0.12-0.17 range; Filippo's Elfnote hand, Lucina first or Regina's quick
// Summon first, differs by less). An entry is keyed by the deck's engine cards in the hand (hand
// traps and other non-engine cards are left out: the line doesn't use them). It holds the best few
// first plays, each with its line (the opponent passing), its end of turn, the end counting the
// format's hand traps (weighted by how often they're played), and per hand trap what it costs,
// where, and the line to switch to after it.
//
// A hand without an entry of its own uses the entry with the most engine cards whose key is inside
// it: that line still works, the planner adds the rest (see find()).
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "carddb.h"
#include "deck.h"
#include "search.h"

namespace ygoe {

class Evaluator;
class PieceGuide;

struct BookHit {
	uint32_t code = 0;      // the hand trap (script id)
	double chance = 0;      // that it's the one they hold
	double damage = 0;      // end of turn lost to its worst hit
	std::string where;      // the step it hits worst
	size_t at = 0;          // line steps played when it hits there
	std::vector<Step> reply;  // the line to switch to after it
};

struct BookLine {
	std::string first;      // the first play
	double clean = 0, held = 0;  // of the best build's line (the steps below)
	std::vector<Step> steps;  // from the start of the turn, the opponent passing
	std::vector<BookHit> hits;
	// Over the builds of the entry: how many judged this first play, how many ranked it first, and
	// the sums of its scores (one build is noisy: 8 Dec, 5 of 12 keys built twice agreed).
	int builds = 0, wins = 0;
	double held_sum = 0, clean_sum = 0;
	double mean_held() const { return builds ? held_sum / builds : held; }
	// A real play in it (not only passing to the End Phase: a hand that can't start).
	bool plays() const;
	double mean_clean() const { return builds ? clean_sum / builds : clean; }
};

struct BookEntry {
	std::vector<uint32_t> key;     // engine cards in the hand (script ids, sorted)
	std::vector<uint32_t> filler;  // the other cards of the hand it was built with (script ids)
	std::vector<BookLine> lines;   // best first (by average held)
	int builds = 0;                // times it was built
	int day = 0;                   // the day it was last built (days since 1970, UTC)
	double seconds = 0;            // its budget
	std::string built;             // the run / commit that built it
};

class OpeningBook {
public:
	std::string deck;  // the deck it was built for (name)
	// 2 (10 Dec): fillers drawn from all the deck's non-engine cards, and playable; 3 (10 Dec): lines
	// scored with the opponent passing (the planned line's own end counted the cards a sampled
	// opponent threw away in `me`'s turn). Entries of a book before the current version are reduced to
	// one build each (ygoe-cli book), to be confirmed under the new rules. 4 (11 Dec): lines get the
	// bot's cleanup (plays that add nothing dropped: hand traps summoned for no reason), and are
	// planned again on a sample where a draw makes them stop fitting (Pot of Desires).
	static constexpr int VERSION = 4;
	int version = VERSION;
	// The deck list's cards it was built with (book_cards): a list renamed with the same cards keeps
	// its book whole (--carry; 11 Dec, the same lists got a new name every day).
	std::string cards;
	std::vector<BookEntry> entries;
	bool parse(const CardDB& db, const std::string& json_text, std::string* err = nullptr);
	std::string to_json(const CardDB& db) const;
	// Adds or replaces the entry with the same key.
	void put(BookEntry e);
	// Adds one build of an entry (build_book_entry): its first plays join the entry's records (a
	// build's best line replaces the stored one when it scores better), its top one gets a win.
	void add_build(BookEntry built);
	const BookEntry* exact(const std::vector<uint32_t>& key) const;
	// The entry for a hand with these engine cards: its own, else the one with the most engine cards
	// whose key is inside it (null: none; an entry whose best play is to end the turn, a card that can't
	// start alone, isn't taken for part of a hand). `is_exact` says which. Settled entries only, unless asked.
	const BookEntry* find(const std::vector<uint32_t>& hand_key, bool* is_exact = nullptr, bool settled_only = true) const;
	size_t size() const { return entries.size(); }
	size_t settled() const;
};

// An entry whose builds agree enough to play: built at least twice, and its top first play won 3
// builds, or leads every other first play on average by 0.05 (or it was built 5 times: the best on
// average).
bool book_settled(const BookEntry& e);
// The order of an entry's lines, `n` its builds (OpeningBook::add_build).
bool book_line_before(const BookLine& x, const BookLine& y, int n);
// A deck's cards (main, Extra, Side: script ids, sorted), as OpeningBook::cards.
std::string book_cards(const CardDB& db, const Deck& deck);

// The name of a line's first play, as builds vote on it: the first play of a card of the key. A line
// that opens with a filler card (a hand trap Normal Summoned as a body) is named by the key's first
// play after it (11 Dec: the filler is drawn per build, so "Normal Summon Mulcharmy Fuwalos" and
// "Activate Ars Magna of Infinity and Finity" split one opening's votes and the entry never settled).
// The line's own steps aren't changed: replayed on a hand without that filler, a stand-in body plays it
// (replay_labels) or the next line does.
std::string book_label(const CardDB& db, const std::vector<uint32_t>& key, const std::vector<Step>& steps, const std::string& label);
// The entry's lines named by book_label, those named the same merged (their builds, wins and sums
// added; the better line's steps kept). True if anything changed.
bool book_relabel(const CardDB& db, BookEntry& e);
// A line where `me` activates one of the filler's hand traps (a non-engine hand trap outside the key):
// going first, with the opponent passing, it answers nothing (11 Dec: Junoldo's entry chained Ash
// Blossom in its own End Phase). Such a line isn't kept.
bool book_uses_filler_trap(const CardDB& db, const Evaluator& ev, const std::vector<uint32_t>& key, const std::vector<Step>& steps);



// `steps` (built for player 0, as the book is) for `player`.
std::vector<Step> book_steps_for(const std::vector<Step>& steps, uint8_t player);

// The deck's engine cards among `cards` (script ids, sorted, copies kept): the key of a hand.
std::vector<uint32_t> engine_key(const CardDB& db, const Evaluator& ev, uint8_t player, const std::vector<uint32_t>& cards);

// The keys of a deck's opening hands, in the order they're worth building: first the keys of one or
// two engine cards (most other hands contain one), by how many sampled hands contain them, then the
// rest by how many hands are exactly them.
struct HandKey {
	std::vector<uint32_t> key;
	int exact = 0;   // sampled hands whose key it is
	int covers = 0;  // sampled hands whose key contains it
};
struct HandKeys {
	int samples = 0;
	std::vector<HandKey> keys;
	// The deck's hand traps (script ids, different cards first, by copies): what a hand built for a key
	// is filled with. Hand traps only: a body the line could start from (Comic Cat in Toon, Gallant
	// Bandit in Elfnote) would make the entry its line, not the key's (9 Dec).
	std::vector<uint32_t> filler;
	// The deck's non-engine cards, a script id per copy, and which of them are hand traps: each build of
	// an entry fills its hand with a draw from them (draw_filler; 10 Dec, Filippo: the hand traps alone
	// left Angelechy Problem nothing to discard, Dominus traps are what it discards).
	std::vector<uint32_t> nonengine, hand_traps;
	// Share of the sampled hands with an exact entry, and with an exact or subset entry, in `book`.
	std::pair<double, double> coverage(const OpeningBook& book) const;
	std::vector<std::vector<uint32_t>> sampled;  // each sampled hand's key (for coverage)
};
HandKeys opening_keys(const CardDB& db, const Evaluator& ev, const Deck& deck, int hand_size, int samples, uint64_t seed);

// Builds the entry for `key` going first with `deck`: a hand of the key's cards filled with
// `filler`, the opponent's hidden hand drawn from the format's decks (the deck library, by how often
// each is met), the first plays found and judged against their hand traps for up to `seconds`.
// n of the deck's non-engine cards, drawn as a hand would draw them (seeded: each build its own).
std::vector<uint32_t> draw_filler(const HandKeys& hk, size_t n, uint64_t seed);

// One build of the entry for a key. The hand is the key plus `filler`; the filler can be played (a body,
// a cost), but its hand traps aren't activated (`hand_traps`: going first they answer nothing).
// `known`: lines the book already has for this hand (the entry's own, its smaller keys'), replayed on
// this build's hand and judged with the search's (11 Dec: a build that missed a combo an earlier build
// found scored passing higher, and the same hand went 0.45 / 0.69 / 0.49 over three builds).
BookEntry build_book_entry(const CardDB& db, ScriptCache& scripts, const Deck& deck, const std::vector<uint32_t>& key,
                           const std::vector<uint32_t>& filler, const SearchConfig& base, double seconds, uint64_t seed,
                           const std::function<void(const std::string&)>& log = {},
                           const std::vector<uint32_t>& hand_traps = {},
                           const std::vector<std::vector<Step>>& known = {});

}  // namespace ygoe
