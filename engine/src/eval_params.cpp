#include "eval_params.h"

#include "json.h"

namespace ygoe {

bool EvalParams::parse(const std::string& text, std::string* err) {
	std::string e;
	auto v = json::Value::parse(text, &e);
	if(!v.is_object()) {
		if(err)
			*err = "eval params: " + (e.empty() ? std::string("not a JSON object") : e);
		return false;
	}
	hand_trap_prior = v["hand_trap_prior"].num(0);
	early_answer = v["early_answer"].num(0) > 0.5;
	return true;
}

}  // namespace ygoe
