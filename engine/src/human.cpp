#include "human.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <sstream>

#include "carddb.h"
#include "json.h"
#include "live.h"
#include "policy.h"
#include "search.h"

namespace ygoe {

double human_weight(double gap) {
	if(gap <= 0.02)
		return 1.0;
	return std::max(0.1, std::exp(-(gap - 0.02) / 0.05));
}

namespace {
bool judged(DecisionType t) {
	return t == DecisionType::Idle || t == DecisionType::Battle || t == DecisionType::Chain || t == DecisionType::EffectYesNo;
}
}  // namespace

std::vector<std::string> human_examples(const CardDB& db, ScriptCache& scripts, const std::string& replay_json, const std::string& game,
                                        const HumanExampleConfig& cfg, HumanExampleStats* stats) {
	return human_examples(db, scripts, json::Value::parse(replay_json), game, cfg, stats);
}

std::vector<std::string> human_examples(const CardDB& db, ScriptCache& scripts, const json::Value& v, const std::string& game,
                                        const HumanExampleConfig& cfg, HumanExampleStats* stats) {
	HumanExampleStats st;
	std::vector<std::string> out;
	auto done = [&] {
		if(stats)
			*stats = st;
		return out;
	};
	DuelSetup setup;
	std::vector<ReplayStep> steps;
	if(!v.is_object() || !setup_from_json(v["setup"], setup, &st.error) || !replay_steps_from_json(v["responses"], steps, &st.error)) {
		if(st.error.empty())
			st.error = "not a replay";
		return done();
	}
	LiveDuel live(db, scripts, setup, steps, 0);
	if(!live.ok()) {
		st.error = live.error();
		return done();
	}
	live.set_threads(cfg.threads);
	const Policy features(db);
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
	for(const auto& step : steps) {
		if(!step.top && !live.duel().ended()) {
			const Decision d = live.duel().decision();
			if(judged(d.type) && !d.minor && d.options.size() >= 2) {
				++st.decisions;
				size_t chosen = d.options.size();
				for(size_t k = 0; k < d.options.size() && chosen == d.options.size(); ++k)
					if(d.options[k].response == step.answer)
						chosen = k;
				if(chosen < d.options.size() && st.examples < cfg.max_decisions && elapsed() < cfg.game_seconds) {
					const SearchOutput so = live.value_moves(cfg.iterations, cfg.decision_seconds, cfg.guesses);
					std::map<std::string, const MoveStats*> by_label;
					int total = 0;
					for(const auto& m : so.moves) {
						by_label[m.label] = &m;
						total += m.visits;
					}
					const int enough = std::max(3, total / 25);
					double best = -1;
					for(const auto& m : so.moves)
						if(m.visits >= enough)
							best = std::max(best, m.mean);
					auto it = by_label.find(d.options[chosen].label);
					if(best >= 0 && it != by_label.end() && it->second->visits > 0) {
						const double gap = std::max(0.0, best - it->second->mean);
						const double w = human_weight(gap);
						const PolicyContext c{live.duel().turn_player(), live.steps_this_turn(), live.duel().chain_depth()};
						std::ostringstream o;
						o.imbue(std::locale::classic());
						o << "{\"kind\":\"hex\",\"game\":" << json::quote(game) << ",\"g\":" << json::quote(game) << ",\"o\":[";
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
						o << "],\"t\":[";
						for(size_t i = 0; i < d.options.size(); ++i)
							o << (i ? "," : "") << (i == chosen ? 1 : 0);
						char wb[64];
						std::snprintf(wb, sizeof wb, "],\"w\":%.4f,\"gap\":%.4f}", w * kHumanScale, gap);
						o << wb;
						out.push_back(o.str());
						++st.examples;
						st.weight += w;
						st.full += w >= 1.0;
					}
				}
			}
		}
		if(!live.apply_step(step))
			break;
	}
	return done();
}

}  // namespace ygoe
