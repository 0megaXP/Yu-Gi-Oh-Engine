// Evaluator settings that are tested in the arena before they count (data/eval_params.json):
// a proposal (tools/ml/eval_params.json) is played against the current settings like a new value
// network, and kept only if its bots win (tools/ml/README.md).
//
// File format (JSON): {"version":1, "hand_trap_prior":5}
//   hand_trap_prior: how much a hand trap's measured value in the matchup moves its worth in the
//     hand (data/nonengine_values.json: win rate when drawn early minus when not, for this deck's
//     archetype against the other's; weighted by the games behind it, full from 300). 0 = off.
//   early_answer: 1 = the first-plays answer rule (live.cpp: a non-engine card that stops one of the
//     opponent's first two plays is used unless the search rates holding it clearly better). 0 = off.
//     (12 Dec: 60 paired games measured 0.532 +- 0.041, not proven either way: Filippo had it put to
//     the Learn arena as part of the evaluator settings' proposal.)
#pragma once
#include <string>

namespace ygoe {

struct EvalParams {
	double hand_trap_prior = 0;
	bool early_answer = false;
	bool parse(const std::string& json_text, std::string* err = nullptr);
};

}  // namespace ygoe
