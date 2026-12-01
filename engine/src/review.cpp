#include "review.h"

#include <cstdio>
#include <sstream>

#include "carddb.h"
#include "json.h"
#include "search.h"

namespace ygoe {

namespace {

bool reviewable(const Decision& d) {
	if(d.minor || d.options.size() < 2)
		return false;
	switch(d.type) {
	case DecisionType::Idle:
	case DecisionType::Battle:
	case DecisionType::Chain:
	case DecisionType::EffectYesNo:
	case DecisionType::Card:
	case DecisionType::Option:
		return true;
	default:
		return false;
	}
}

std::string num(double v) {
	char b[32];
	std::snprintf(b, sizeof b, "%.4f", v);
	return b;
}

}  // namespace

std::string review_replay(const CardDB& db, ScriptCache& scripts, const ReviewConfig& cfg) {
	auto stopped = [&] { return cfg.cancel && cfg.cancel->load(); };
	// 1. the decisions to review: walk the replay once
	struct Spot {
		size_t step;
		uint8_t player;
		uint32_t turn, phase;
		DecisionType type;
		std::string played;
	};
	std::vector<Spot> spots;
	{
		LiveDuel walk(db, scripts, cfg.setup, cfg.steps, 0);
		if(!walk.ok())
			return "{\"error\":" + json::quote(walk.error()) + "}";
		for(size_t i = 0; i < cfg.steps.size(); ++i) {
			const ReplayStep& st = cfg.steps[i];
			if(!st.top) {
				const Decision& d = walk.duel().decision();
				if(d.player < 2 && (cfg.players & (1 << d.player)) && reviewable(d))
					for(const auto& o : d.options)
						if(o.response == st.answer) {
							spots.push_back({i, d.player, walk.duel().turn(), walk.duel().phase(), d.type, o.label});
							break;
						}
			}
			if(!walk.apply_step(st))
				break;
		}
	}

	// 2. each one: the position rebuilt, searched as its player would
	std::ostringstream o;
	o.imbue(std::locale::classic());
	o << "{\"decisions\":" << spots.size() << ",\"moments\":[";
	int done = 0;
	bool first = true;
	for(const Spot& sp : spots) {
		if(stopped())
			break;
		if(cfg.progress)
			cfg.progress(done, static_cast<int>(spots.size()));
		LiveDuel live(db, scripts, cfg.setup, cfg.steps, sp.step);
		if(!live.ok())
			break;
		live.set_iterations(cfg.iterations);
		SearchOutput out;
		bool got = false;
		live.set_search_hook([&](const Decision& d, const SearchOutput& so) {
			if(!got && d.player == sp.player && d.type == sp.type) {
				out = so;
				got = true;
			}
		});
		live.bot_move(BotLevel::Normal);
		++done;
		if(!got || out.moves.empty())
			continue;  // answered without a search (a single sensible answer)
		const MoveStats& best = out.moves.front();
		const MoveStats* played = nullptr;
		for(const auto& m : out.moves)
			if(m.label == sp.played)
				played = &m;
		o << (first ? "" : ",") << "{\"step\":" << sp.step << ",\"turn\":" << sp.turn
		  << ",\"phase\":" << sp.phase << ",\"player\":" << int(sp.player) << ",\"type\":\"" << decision_name(sp.type)
		  << "\",\"played\":" << json::quote(sp.played) << ",\"played_mean\":" << (played ? num(played->mean) : "null")
		  << ",\"best\":" << json::quote(best.label) << ",\"best_mean\":" << num(best.mean)
		  << ",\"loss\":" << (played ? num(best.mean - played->mean) : num(best.mean)) << ",\"top\":[";
		for(size_t k = 0; k < out.moves.size() && k < 3; ++k)
			o << (k ? "," : "") << "{\"label\":" << json::quote(out.moves[k].label) << ",\"mean\":" << num(out.moves[k].mean)
			  << ",\"visits\":" << out.moves[k].visits << "}";
		o << "]}";
		first = false;
	}
	if(cfg.progress)
		cfg.progress(done, static_cast<int>(spots.size()));
	o << "],\"reviewed\":" << done << ",\"cancelled\":" << (stopped() ? "true" : "false") << "}";
	return o.str();
}

}  // namespace ygoe
