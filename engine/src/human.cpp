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
#include "nonengine.h"
#include "teach.h"
#include "ocgapi_constants.h"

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
	TeachRecorder teach;  // moves the engine rates far below its own: positions to ask Filippo (teach.h)
	std::vector<std::string> recent;
	size_t at = 0;
	for(const auto& step : steps) {
		if(!step.top && !live.duel().ended()) {
			const Decision d = live.duel().decision();
			if(judged(d.type) && !d.minor && d.options.size() >= 2 && (cfg.players & (1 << d.player))) {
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
						if(cfg.teach)
							teach.on_human(live, d, so, d.options[chosen].label, gap, recent, at);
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
						if(cfg.on_example)
							cfg.on_example(out.back());
						++st.examples;
						st.weight += w;
						st.full += w >= 1.0;
					}
				}
			}
		}
		if(!step.top && !live.duel().ended()) {
			const Decision& d = live.duel().decision();
			for(const auto& o : d.options)
				if(o.response == step.answer) {
					recent.push_back("turn " + std::to_string(live.duel().turn()) + " P" + std::to_string(d.player) + " " +
					                 decision_name(d.type) + ": " + o.label);
					break;
				}
			if(recent.size() > 6)
				recent.erase(recent.begin());
		}
		if(!live.apply_step(step))
			break;
		++at;
	}
	if(cfg.teach) {
		const auto cands = teach.finish(2);
		if(!cands.empty()) {
			Deck dk[2];
			for(int p = 0; p < 2; ++p) {
				dk[p].main = setup.players[p].main;
				dk[p].main.insert(dk[p].main.end(), setup.players[p].hand.begin(), setup.players[p].hand.end());
				dk[p].extra = setup.players[p].extra;
			}
			const std::string names[2] = {"", ""};
			const int arch[2] = {static_cast<int>(archetype_key(db, dk[0])), static_cast<int>(archetype_key(db, dk[1]))};
			const std::string replay = "{\"setup\":" + setup_to_json(setup) + ",\"responses\":" + replay_steps_json(steps) + "}";
			out.push_back(teach_game_line(game, replay, names, arch, cands));
			if(cfg.on_example)
				cfg.on_example(out.back());
		}
	}
	return done();
}

std::vector<std::string> replay_starts(const CardDB& db, ScriptCache& scripts, const json::Value& v, int max_starts, std::string* error) {
	std::vector<std::string> out;
	std::string err;
	DuelSetup setup;
	std::vector<ReplayStep> steps;
	if(!v.is_object() || !setup_from_json(v["setup"], setup, &err) || !replay_steps_from_json(v["responses"], steps, &err)) {
		if(error)
			*error = err.empty() ? "not a replay" : err;
		return out;
	}
	LiveDuel live(db, scripts, setup, steps, 0);
	if(!live.ok()) {
		if(error)
			*error = live.error();
		return out;
	}
	// the whole decks (script ids, as the evaluator reads them): what was left in the Deck at the
	// start and the opening hands
	std::vector<uint32_t> main[2], extra[2];
	for(int p = 0; p < 2; ++p) {
		for(auto c : setup.players[p].main)
			main[p].push_back(db.script_id(c));
		for(auto c : setup.players[p].hand)
			main[p].push_back(db.script_id(c));
		for(auto c : setup.players[p].extra)
			extra[p].push_back(db.script_id(c));
	}
	auto list = [](std::ostringstream& o, const std::vector<uint32_t>& l) {
		o << "[";
		for(size_t i = 0; i < l.size(); ++i)
			o << (i ? "," : "") << l[i];
		o << "]";
	};
	uint32_t last_turn = 0;
	for(const auto& step : steps) {
		if(static_cast<int>(out.size()) >= max_starts || live.duel().ended())
			break;
		if(!step.top) {
			const Decision& d = live.duel().decision();
			const Board b = live.duel().board();
			if(d.type == DecisionType::Idle && d.player == b.turn_player && b.phase == PHASE_MAIN1 && b.turn >= 2 && b.turn != last_turn &&
			   !main[0].empty() && !main[1].empty()) {
				last_turn = b.turn;
				const uint8_t order[2] = {b.turn_player, static_cast<uint8_t>(1 - b.turn_player)};
				std::ostringstream o;
				o.imbue(std::locale::classic());
				o << "{\"kind\":\"start\",\"src\":\"sim\",\"turn\":" << b.turn << ",\"lp\":[" << b.lp[order[0]] << "," << b.lp[order[1]]
				  << "],\"decks\":[";
				for(int k = 0; k < 2; ++k) {
					o << (k ? "," : "") << "{\"main\":";
					list(o, main[order[k]]);
					o << ",\"extra\":";
					list(o, extra[order[k]]);
					o << "}";
				}
				o << "],\"hand\":[";
				for(int k = 0; k < 2; ++k) {
					std::vector<uint32_t> h;
					for(const auto& c : b.hand[order[k]])
						if(c.code)
							h.push_back(c.code);
					o << (k ? "," : "");
					list(o, h);
				}
				o << "],\"hand_size\":[" << b.hand[order[0]].size() << "," << b.hand[order[1]].size() << "],\"placed\":[";
				for(int k = 0; k < 2; ++k) {
					o << (k ? "," : "") << "[";
					bool f = true;
					for(const auto* zone : {&b.mzone[order[k]], &b.szone[order[k]], &b.grave[order[k]], &b.banished[order[k]]})
						for(const auto& c : *zone) {
							if(!c.code || (c.type & TYPE_TOKEN))
								continue;
							o << (f ? "" : ",") << "{\"c\":" << c.code << ",\"l\":" << int(c.loc) << ",\"s\":" << c.seq << ",\"p\":" << c.pos << "}";
							f = false;
						}
					o << "]";
				}
				o << "]}";
				out.push_back(o.str());
			}
		}
		if(!live.apply_step(step))
			break;
	}
	return out;
}

}  // namespace ygoe
