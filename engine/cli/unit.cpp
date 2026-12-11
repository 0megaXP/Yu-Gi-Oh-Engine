// ygoe-cli unit: exact checks of the evaluator and the bot's rules on positions built by hand (no
// search, nothing random): fast and stable, unlike the bot-on-replay checks in tools/test.sh.
// Prints one line per check and fails on the first wrong one.
#include <algorithm>
#include <cmath>
#include <memory>
#include <cstdio>
#include <string>
#include <vector>

#include "carddb.h"
#include "deck.h"
#include "eval_params.h"
#include "evaluate.h"
#include "human.h"
#include "ocgapi_constants.h"
#include "search.h"
#include "card.h"
#include "field.h"
#include "interpreter.h"
#include <chrono>
#include <random>

namespace ygoe {

namespace {

constexpr uint32_t kAsh = 14558127, kOgre = 59438930, kVeiler = 97268402, kSkull = 67750322, kEvilBox = 8915275,
                   kImpulse = 40366667, kTerraforming = 73628505;

int failures = 0;
void check(bool ok, const char* what) {
	std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if(!ok)
		++failures;
}

CardView card(const CardDB& db, uint32_t code, uint32_t pos, uint8_t owner = 0) {
	CardView c;
	c.code = code;
	c.pos = pos;
	c.owner = owner;
	if(const CardInfo* i = db.get(db.script_id(code))) {
		c.type = i->type;
		c.atk = i->atk;
		c.def = i->def;
		c.level = i->lv();
	}
	return c;
}

Board empty_board() {
	Board b;
	b.turn = 3;
	b.turn_player = 0;
	b.phase = PHASE_MAIN1;
	for(int p = 0; p < 2; ++p)
		b.mzone[p].resize(7), b.szone[p].resize(6);
	for(int p = 0; p < 2; ++p)
		for(int i = 0; i < 20; ++i)
			b.deck[p].push_back(CardView{});
	return b;
}

// The description id of `code`'s lasting lock (one that locks Veiler, LIGHT), 0 if none.
uint64_t lock_hint(const Evaluator& ev, uint32_t code) {
	for(uint64_t i = 0; i < 16; ++i)
		if(ev.effect_locked(std::vector<uint64_t>{(static_cast<uint64_t>(code) << 20) | i}, kVeiler, LOCATION_HAND))
			return (static_cast<uint64_t>(code) << 20) | i;
	return 0;
}

// The rules core's "total equal or greater" check before patch 0008 (it tried every superset of a set
// already reaching the sum): the pruned one must give the same answers.
int32_t sum_greater_reference(const card_vector& mats, int32_t acc, int32_t index, int32_t opmin) {
	while(index < (int32_t)mats.size()) {
		int32_t op1 = mats[index]->sum_param & 0xffff;
		int32_t op2 = (mats[index]->sum_param >> 16) & 0xffff;
		if((acc <= op1 && acc + opmin > op1) || (op2 && acc <= op2 && acc + opmin > op2))
			return TRUE;
		++index;
		if(sum_greater_reference(mats, acc - op1, index, std::min(opmin, op1)))
			return TRUE;
		if(op2 && sum_greater_reference(mats, acc - op2, index, std::min(opmin, op2)))
			return TRUE;
	}
	return FALSE;
}

void check_sum_checks() {
	std::vector<std::unique_ptr<::card>> owned;
	auto make = [&](uint32_t p) {
		owned.push_back(std::make_unique<::card>(nullptr));
		owned.back()->sum_param = p;
		return owned.back().get();
	};
	// 11 Dec: an arena game stuck for 2 h 30 min in check_with_sum_greater_limit (a Ritual's Levels)
	std::mt19937 rng(7);
	int same = 0, cases = 0;
	for(int t = 0; t < 3000; ++t) {
		card_vector mats;
		const int n = 1 + static_cast<int>(rng() % 9);
		for(int i = 0; i < n; ++i) {
			uint32_t p = 1 + rng() % 8;
			if(rng() % 4 == 0)
				p |= (1 + rng() % 8) << 16;  // (a second value, as some cards have)
			mats.push_back(make(p));
		}
		const int32_t acc = 1 + static_cast<int32_t>(rng() % 24);
		// (0xffff: what Group.CheckWithSumGreater passes; a bigger start would overflow acc + opmin)
		field::sum_deadline_ns = 0;
		const bool a = field::check_with_sum_greater_limit(mats, acc, 0, 0xffff, nullptr) != 0;
		const bool b = sum_greater_reference(mats, acc, 0, 0xffff) != 0;
		same += a == b;
		++cases;
	}
	check(same == cases, "rules core: the pruned sum check gives the old answers (3000 random sets of up to 9 cards)");
	// past the script deadline it fails at once: 34 cards that can't reach 1000 would try 2^34 sets
	card_vector big;
	for(int i = 0; i < 34; ++i)
		big.push_back(make(1));
	field::sum_deadline_ns = interpreter::now_ns() + 50'000'000;  // 50 ms
	const auto t0 = std::chrono::steady_clock::now();
	const bool found = field::check_with_sum_greater_limit(big, 1000, 0, 0xffff, nullptr) != 0;
	const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	field::sum_deadline_ns = 0;
	check(!found && secs < 2.0, "rules core: a sum check past the script deadline stops (34 cards, 1000: under 2 s)");
}

}  // namespace

int run_unit(const CardDB& db) {
	check_sum_checks();
	Deck d;
	for(uint32_t c : {kAsh, kOgre, kVeiler, kSkull, kEvilBox, kImpulse, kTerraforming})
		for(int i = 0; i < 3; ++i)
			d.main.push_back(c);
	Evaluator ev(db, d, d);
	ev.set_value_net(nullptr);

	// A2: one "usable hand trap" check; a Dominus Impulse from the hand (EARTH, WIND, LIGHT) locks
	// Veiler (LIGHT) and Ghost Ogre (EARTH), not Ash (FIRE)
	const uint64_t impulse = lock_hint(ev, kImpulse);
	check(impulse != 0, "Dominus Impulse's lock is read from its text");
	std::vector<uint64_t> hints{impulse};
	check(ev.usable_hand_trap(std::vector<uint64_t>{}, 0, kVeiler, LOCATION_HAND), "Veiler is a usable hand trap");
	check(!ev.usable_hand_trap(hints, 0, kVeiler, LOCATION_HAND), "Veiler under Dominus Impulse: a plain monster");
	check(!ev.usable_hand_trap(hints, 0, kOgre, LOCATION_HAND), "Ghost Ogre under Dominus Impulse: a plain monster");
	check(ev.usable_hand_trap(hints, 0, kAsh, LOCATION_HAND), "Ash under Dominus Impulse: still a hand trap (FIRE)");
	check(!ev.usable_hand_trap(std::vector<uint64_t>{}, 0, kEvilBox, LOCATION_HAND), "Evil Box isn't a hand trap");

	// tribute readiness: Evil Box (Level 6) in hand is worth more with a spare monster to tribute
	{
		Board c = empty_board();
		c.hand[0].push_back(card(db, kEvilBox, POS_FACEDOWN));
		Board e = c;
		e.mzone[0][0] = card(db, kAsh, POS_FACEDOWN_DEFENSE);
		const double ready = ev.evaluate(e, 0, 1).value[0] - ev.evaluate(c, 0, 1).value[0];
		std::printf("     a Set Ash next to Evil Box in hand adds %.3f\n", ready);
		check(ready > 0.4, "a Set monster with Evil Box in hand adds its body and the tribute readiness");
	}

	// a hand trap's body on the field counts its ATK: Skull Meister (1700) more than Ash (0)
	{
		Board a = empty_board(), b = empty_board();
		a.mzone[0][0] = card(db, kAsh, POS_FACEUP_ATTACK);
		b.mzone[0][0] = card(db, kSkull, POS_FACEUP_ATTACK);
		const double va = ev.evaluate(a, 0, 1).value[0], vb = ev.evaluate(b, 0, 1).value[0];
		std::printf("     face-up Ash %.3f, face-up Skull Meister %.3f\n", va, vb);
		check(vb > va + 0.1, "face-up Skull Meister's body is worth more than face-up Ash's");
	}

	// what a hand trap in hand stops counts less when the other player has fewer cards in hand
	{
		Board a = empty_board(), b = empty_board();
		a.hand[0].push_back(card(db, kAsh, POS_FACEDOWN));
		b.hand[0].push_back(card(db, kAsh, POS_FACEDOWN));
		for(int i = 0; i < 4; ++i)
			a.hand[1].push_back(card(db, kTerraforming, POS_FACEDOWN, 1));
		const double full = ev.evaluate(a, 0, 1).value[0], none = ev.evaluate(b, 0, 1).value[0];
		std::printf("     Ash in hand, opponent 4 cards %.3f, opponent none %.3f\n", full, none);
		check(full > none, "Ash in hand is worth more while the opponent holds cards");
	}

	// B1: two card features per card (every matchup, this matchup), in range
	{
		Board a = empty_board();
		a.hand[0].push_back(card(db, kAsh, POS_FACEDOWN));
		a.mzone[1][2] = card(db, kSkull, POS_FACEUP_ATTACK, 1);
		a.grave[0].push_back(card(db, kOgre, POS_FACEUP));
		const auto ids = ev.card_ids(a, 0);
		bool in = true;
		for(auto i : ids)
			in = in && i < Evaluator::kCardFeatureDim;
		check(ids.size() == 6 && in, "card features: two per card, in range");
		check(ev.card_ids(a, 1) != ids, "card features depend on whose side they're seen from");
	}

	// C3: a monster in hand that needs a tribute adds next-turn features, ready or waiting
	{
		Board c = empty_board();
		c.hand[0].push_back(card(db, kEvilBox, POS_FACEDOWN));
		Board e = c;
		e.mzone[0][0] = card(db, kAsh, POS_FACEDOWN_DEFENSE);
		const auto waiting = ev.card_ids(c, 0), ready = ev.card_ids(e, 0);
		check(waiting.size() == 4 && ready.size() == 6, "Evil Box in hand: two next-turn features besides its own two");
		check(std::vector<uint32_t>(waiting.begin() + 2, waiting.end()) != std::vector<uint32_t>(ready.begin() + 2, ready.begin() + 4) &&
		          ready.at(4) != waiting.at(2),
		      "ready and waiting are different features");
	}

	// B2: the weight of a real player's move from the engine's valuation
	check(human_weight(0) == 1.0 && human_weight(0.02) == 1.0, "a move within 0.02 of the engine's best: full weight");
	check(std::fabs(human_weight(0.07) - std::exp(-1.0)) < 1e-9, "0.07 below: e^-1");
	check(human_weight(1.0) == 0.1, "far below: a tenth");

	// A1: what a step is, from its fields; label-only steps from their wording
	{
		Step s;
		s.kind = OptKind::Summon, s.code = kAsh, s.label = "whatever";
		check(step_is(s, OptKind::Summon, "Normal Summon ") && !step_set(s), "a step's kind decides, not its label");
		Step l;
		l.label = "Set Ash Blossom & Joyous Spring";
		check(step_set(l) && !step_pass(l), "a label-only step falls back to its wording");
		Step p;
		p.kind = OptKind::Pass, p.code = 0, p.label = "Done selecting";
		p.picks = {1};
		check(step_pass(p), "Pass kind is a pass");
		check(face_up_material_hint(kHintLinkMaterial) && face_up_material_hint(kHintSynchroMaterial) &&
		          !face_up_material_hint(kHintFusionMaterial),
		      "Synchro/Xyz/Link material hints (not Fusion)");
	}

	// B3: the measured hand-trap value moves Ash's worth in hand only when the settings say so
	{
		Board a = empty_board();
		a.hand[0].push_back(card(db, kAsh, POS_FACEDOWN));
		for(int i = 0; i < 4; ++i)
			a.hand[1].push_back(card(db, kTerraforming, POS_FACEDOWN, 1));
		// a deck the measured values know (Angelechy: Ash measured in thousands of games)
		Deck angel;
		std::string err;
		const bool loaded = load_ydk("examples/decks/angelechy_luna_mardelplata_2026-11.ydk", angel, &err);
		Evaluator ea(db, loaded ? angel : d, loaded ? angel : d);
		ea.set_value_net(nullptr);
		auto off = std::make_shared<EvalParams>();
		ea.set_params(off);
		const double v0 = ea.evaluate(a, 0, 1).value[0];
		auto on = std::make_shared<EvalParams>();
		on->hand_trap_prior = 5;
		ea.set_params(on);
		const double v1 = ea.evaluate(a, 0, 1).value[0];
		const double m = ea.measured_hand_trap(0, kAsh);
		std::printf("     Ash measured %.4f: off %.3f, on %.3f\n", m, v0, v1);
		check(!db.nonengine_values() || (loaded && m != 0), "Ash has a measured value in Angelechy");
		check(m == 0 ? v1 == v0 : (v1 != v0 && std::fabs(v1 - v0) <= 0.35 + 1e-9),
		      "hand_trap_prior moves a hand trap's worth by its measured value, within 0.35");
	}

	std::printf("%s\n", failures ? "unit checks failed" : "unit checks passed");
	return failures ? 1 : 0;
}

}  // namespace ygoe
