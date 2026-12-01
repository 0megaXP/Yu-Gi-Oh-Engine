package com.ygoengine

import java.io.Closeable
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject

enum class BotLevel(internal val wire: Int, val label: String) {
    /** Plays from simple priorities, no lookahead. Instant. */
    EASY(0, "Easy"),
    /** Plans each turn with a short search. */
    NORMAL(1, "Normal"),
    /** Plans each turn with a longer search. */
    STRONG(2, "Strong"),
}

/**
 * One duel played step by step. Player 0 goes first; both start with 5 random cards.
 *
 * Get one from [YgoEngine.newDuel]. Calls are serialised; close it before closing the engine.
 * The bot plans with full knowledge of the game state (it can see your hand).
 */
class LiveDuel internal constructor(private var handle: Long) : Closeable {
    private val lock = Mutex()

    suspend fun state(): DuelState = call { DuelParse.state(JSONObject(YgoNative.liveState(it))) }

    /** Answers the current decision with option [index]; returns false if that is not allowed now. */
    suspend fun respond(index: Int): Boolean = call { YgoNative.liveRespond(it, index) }

    /**
     * A person's Card, Tribute or Sum selection made card by card ([DuelDecision.pick]): picks or
     * unpicks its card [index], answers with the cards picked once they make a legal selection
     * ([DuelPickChoices.ready]), or unpicks them all. False when not allowed now.
     */
    suspend fun togglePick(index: Int): Boolean = respond(PICK_TOGGLE + index)
    suspend fun confirmPick(): Boolean = respond(PICK_CONFIRM)
    suspend fun clearPick(): Boolean = respond(PICK_CLEAR)

    /** Lets the bot answer the current decision (for whichever player has to decide). Returns its move. */
    suspend fun botMove(level: BotLevel): String = call { YgoNative.liveBot(it, level.wire) }

    /** Makes a thinking bot decide now with what it has found so far. */
    fun hurryBot() {
        if (handle != 0L) YgoNative.liveCancel(handle)
    }

    override fun close() {
        val h = handle
        handle = 0
        if (h != 0L) {
            YgoNative.liveCancel(h)
            kotlinx.coroutines.runBlocking { lock.withLock { YgoNative.liveDestroy(h) } }
        }
    }

    private companion object {
        const val PICK_TOGGLE = 1_000_000
        const val PICK_CONFIRM = 2_000_000
        const val PICK_CLEAR = 2_000_001
    }

    private suspend fun <T> call(f: (Long) -> T): T = withContext(Dispatchers.Default) {
        lock.withLock {
            check(handle != 0L) { "duel is closed" }
            f(handle)
        }
    }
}

// ------------------------------------------------------------------ state

/** A card in a hand or pile. [slot]: its place there (-1 from older engines); [faceUp]: a face-up Pendulum in the Extra Deck. */
data class DuelCard(val code: Long, val name: String, val slot: Int = -1, val faceUp: Boolean = false)

/** A card in a Monster or Spell & Trap Zone. [position] is "atk", "def" or "set". */
data class ZoneCard(
    val code: Long,
    val name: String,
    val position: String,
    val atk: Int,
    val def: Int,
    val materials: Int,
    val isMonster: Boolean,
) {
    val faceDown: Boolean get() = position == "set"
}

data class PlayerState(
    val lp: Int,
    val hand: List<DuelCard>,
    val deckCount: Int,
    val extra: List<DuelCard>,
    val graveyard: List<DuelCard>,
    val banished: List<DuelCard>,
    /** 7 slots: 0–4 Main Monster Zones, 5–6 Extra Monster Zones (shared). Null = empty. */
    val monsters: List<ZoneCard?>,
    /** 8 slots: 0–4 Spell & Trap Zones, 5 Field Zone, 6–7 Pendulum Zones. Null = empty. */
    val spells: List<ZoneCard?>,
)

/**
 * One answer to a decision. [kind]: summon, spsummon, mset, sset, reposition, activate, attack,
 * battle, main2, end, select, yes, no, pass, choose. Engines from Dec 2026 also say where things are:
 * [place] the card the answer is about, [cards] the cards of a whole selection, [zone] the zone
 * picked (zone choices), [position] the battle position (POS_* bits, position choices), [effect]
 * the effect's own text.
 */
data class DuelOption(
    val label: String,
    val code: Long,
    val kind: String,
    val place: DuelPlace? = null,
    val effect: String = "",
    val cards: List<DuelPlace> = emptyList(),
    val zone: DuelPlace? = null,
    val position: Int = 0,
)

/** A card a selection can pick ([DuelPickChoices]); [param]: what it counts for (Tributes, Levels). */
data class PickableCard(val code: Long, val name: String, val place: DuelPlace, val param: Int)

/**
 * A person's Card, Tribute or Sum selection, picked card by card ([LiveDuel.togglePick]): between
 * [min] and [max] cards, the ones [picked] so far (indices into [cards]), [ready] when they make a
 * legal selection. [sum]: the total a Sum selection needs (exactly, or [atLeast]).
 */
data class DuelPickChoices(
    val min: Int,
    val max: Int,
    val cancelable: Boolean,
    val sum: Int,
    val atLeast: Boolean,
    val cards: List<PickableCard>,
    val picked: List<Int>,
    val ready: Boolean,
)

data class DuelDecision(
    val player: Int,
    val type: String,
    val prompt: String,
    val options: List<DuelOption>,
    /** A person's selection to make card by card (engines from Dec 2026); null otherwise. */
    val pick: DuelPickChoices? = null,
)

/** A place on the board: player, location (ygopro LOCATION_* bits), slot and position. */
data class DuelPlace(val player: Int, val location: Int, val sequence: Int, val position: Int) {
    val faceDown: Boolean get() = position and 0xA != 0

    companion object {
        const val DECK = 0x01
        const val HAND = 0x02
        const val MONSTER_ZONE = 0x04
        const val SPELL_ZONE = 0x08
        const val GRAVEYARD = 0x10
        const val BANISHED = 0x20
        const val EXTRA = 0x40
        const val MATERIAL = 0x80
    }
}

/** A card changing place, in the order it happened (for animations). Code is 0 if unknown. */
data class DuelMove(val code: Long, val from: DuelPlace, val to: DuelPlace)

/** A card or effect activated at [place]; [afterMoves] of this state's [DuelState.moves] came before it. */
data class DuelActivation(val code: Long, val place: DuelPlace, val afterMoves: Int)

/** An attack: the attacker at [from], its target at [to] (null: a direct attack); [afterMoves] as for [DuelActivation]. */
data class DuelAttack(val from: DuelPlace, val to: DuelPlace?, val afterMoves: Int)

/**
 * A card an effect targets ([target]), or picks without targeting (shown by its script), at
 * [place]; [link] is the chain link doing it (1 = first), [source] that link's card.
 * [afterMoves] of this state's [DuelState.moves] came before it. [name] can be a face-down card's.
 */
data class DuelPick(
    val code: Long,
    val name: String,
    val place: DuelPlace,
    val target: Boolean,
    val link: Int,
    val source: Long,
    val afterMoves: Int,
)

/** One link of the chain on the board. [state]: "waiting", "resolving" or "resolved". */
data class DuelChainLink(
    val code: Long,
    val name: String,
    val player: Int,
    val place: DuelPlace,
    /** The effect's own text when the card has more than one ("" otherwise). */
    val effect: String,
    val negated: Boolean,
    val state: String,
    val picks: List<DuelPick>,
)

/**
 * For saving the duel as a replay: the setup (sent once, in the first state) and the answers
 * given since the previous state, in order. Engines before Nov 2026 send neither.
 */
data class DuelRecord(val setup: String?, val responses: List<String>, val step: Int)

data class DuelState(
    val turn: Int,
    val turnPlayer: Int,
    val phase: String,
    val ended: Boolean,
    /** 0 or 1, 2 for a draw, -1 while playing. */
    val winner: Int,
    val lastMove: String,
    val players: List<PlayerState>,
    /** Who must decide what now; null when the duel is over. */
    val decision: DuelDecision?,
    /** Log lines since the previous state; "[P0]"/"[P1]" stand for the players. */
    val log: List<String>,
    /** For each log line, the player it's about (0/1), or -1. */
    val logPlayers: List<Int> = emptyList(),
    /** Cards that changed place since the previous state. */
    val moves: List<DuelMove> = emptyList(),
    /** Cards and effects activated since the previous state, in order. */
    val activations: List<DuelActivation> = emptyList(),
    /** Cards targeted or picked by effects since the previous state, in order. */
    val picks: List<DuelPick> = emptyList(),
    /** Attacks declared since the previous state, in order (engines from Dec 2026). */
    val attacks: List<DuelAttack> = emptyList(),
    /** The chain as it stands now (being built or resolving), link 1 first; empty when none. */
    val chain: List<DuelChainLink> = emptyList(),
    /** Null with an engine that can't save replays. */
    val record: DuelRecord? = null,
    /** Watching a replay ([YgoEngine.openReplay]): the steps applied and the steps in all (0 otherwise). */
    val replayAt: Int = 0,
    val replayOf: Int = 0,
)

internal object DuelParse {
    private fun cards(a: JSONArray?): List<DuelCard> =
        if (a == null) emptyList() else (0 until a.length()).map {
            a.getJSONObject(it).let { o -> DuelCard(o.optLong("code"), o.optString("name"), o.optInt("s", -1), o.optBoolean("up")) }
        }

    private fun spot(o: JSONObject?): DuelPlace? = o?.let { DuelPlace(it.optInt("p"), it.optInt("l"), it.optInt("s"), 0) }

    private fun slots(a: JSONArray?): List<ZoneCard?> =
        if (a == null) emptyList() else (0 until a.length()).map { i ->
            if (a.isNull(i)) null else a.getJSONObject(i).let { o ->
                ZoneCard(o.optLong("code"), o.optString("name"), o.optString("pos"), o.optInt("atk"), o.optInt("def"),
                    o.optInt("materials"), o.optBoolean("monster"))
            }
        }

    fun state(o: JSONObject): DuelState {
        if (o.has("error")) throw EngineException(o.getString("error"))
        val players = o.getJSONArray("players").let { a ->
            (0 until a.length()).map { i ->
                val p = a.getJSONObject(i)
                PlayerState(
                    lp = p.optInt("lp"),
                    hand = cards(p.optJSONArray("hand")),
                    deckCount = p.optInt("deck"),
                    extra = cards(p.optJSONArray("extra")),
                    graveyard = cards(p.optJSONArray("grave")),
                    banished = cards(p.optJSONArray("banished")),
                    monsters = slots(p.optJSONArray("monsters")),
                    spells = slots(p.optJSONArray("spells")),
                )
            }
        }
        val decision = o.optJSONObject("decision")?.let { d ->
            val opts = d.getJSONArray("options")
            DuelDecision(
                player = d.optInt("player"),
                type = d.optString("type"),
                prompt = d.optString("prompt"),
                options = (0 until opts.length()).map { i ->
                    opts.getJSONObject(i).let {
                        DuelOption(
                            it.optString("label"), it.optLong("code"), it.optString("kind"), spot(it.optJSONObject("place")),
                            it.optString("effect"),
                            it.optJSONArray("cards")?.let { c -> (0 until c.length()).mapNotNull { k -> spot(c.optJSONObject(k)) } } ?: emptyList(),
                            spot(it.optJSONObject("zone")), it.optInt("pos"),
                        )
                    }
                },
                pick = d.optJSONObject("pick")?.let { p ->
                    val cs = p.optJSONArray("cards")
                    DuelPickChoices(
                        min = p.optInt("min"), max = p.optInt("max"), cancelable = p.optBoolean("cancelable"), sum = p.optInt("sum"),
                        atLeast = p.optBoolean("at_least"),
                        cards = cs?.let { a ->
                            (0 until a.length()).map { k ->
                                a.getJSONObject(k).let { c ->
                                    PickableCard(c.optLong("code"), c.optString("name"), spot(c.optJSONObject("place")) ?: DuelPlace(0, 0, 0, 0), c.optInt("param"))
                                }
                            }
                        } ?: emptyList(),
                        picked = p.optJSONArray("picked")?.let { a -> (0 until a.length()).map { a.optInt(it) } } ?: emptyList(),
                        ready = p.optBoolean("ready"),
                    )
                },
            )
        }
        val log = o.optJSONArray("log")?.let { a -> (0 until a.length()).map { a.getString(it) } } ?: emptyList()
        val logPlayers = o.optJSONArray("log_players")?.let { a -> (0 until a.length()).map { a.optInt(it, -1) } } ?: emptyList()
        fun place(a: JSONArray?) = DuelPlace(a?.optInt(0) ?: 0, a?.optInt(1) ?: 0, a?.optInt(2) ?: 0, a?.optInt(3) ?: 0)
        val moves = o.optJSONArray("moves")?.let { a ->
            (0 until a.length()).map { i ->
                a.getJSONObject(i).let { m -> DuelMove(m.optLong("code"), place(m.optJSONArray("from")), place(m.optJSONArray("to"))) }
            }
        } ?: emptyList()
        val activations = o.optJSONArray("activations")?.let { a ->
            (0 until a.length()).map { i ->
                a.getJSONObject(i).let { x -> DuelActivation(x.optLong("code"), place(x.optJSONArray("place")), x.optInt("after")) }
            }
        } ?: emptyList()
        fun pick(x: JSONObject) = DuelPick(x.optLong("code"), x.optString("name"), place(x.optJSONArray("place")),
            x.optBoolean("target"), x.optInt("link"), x.optLong("source"), x.optInt("after"))
        val picks = o.optJSONArray("picks")?.let { a -> (0 until a.length()).map { pick(a.getJSONObject(it)) } } ?: emptyList()
        val attacks = o.optJSONArray("attacks")?.let { a ->
            (0 until a.length()).map { i ->
                a.getJSONObject(i).let { x -> DuelAttack(place(x.optJSONArray("from")), x.optJSONArray("to")?.let { place(it) }, x.optInt("after")) }
            }
        } ?: emptyList()
        val chain = o.optJSONArray("chain")?.let { a ->
            (0 until a.length()).map { i ->
                a.getJSONObject(i).let { c ->
                    DuelChainLink(
                        c.optLong("code"), c.optString("name"), c.optInt("player"), place(c.optJSONArray("place")),
                        c.optString("effect"), c.optBoolean("negated"), c.optString("state"),
                        c.optJSONArray("picks")?.let { p -> (0 until p.length()).map { pick(p.getJSONObject(it)) } } ?: emptyList(),
                    )
                }
            }
        } ?: emptyList()
        val record = if (!o.has("step")) null else DuelRecord(
            setup = o.optJSONObject("setup")?.toString(),
            responses = o.optJSONArray("responses")?.let { a -> (0 until a.length()).map { a.getString(it) } } ?: emptyList(),
            step = o.optInt("step"),
        )
        return DuelState(
            turn = o.optInt("turn"),
            turnPlayer = o.optInt("turn_player"),
            phase = o.optString("phase"),
            ended = o.optBoolean("ended"),
            winner = o.optInt("winner", -1),
            lastMove = o.optString("last_move"),
            players = players,
            decision = decision,
            log = log,
            logPlayers = logPlayers,
            moves = moves,
            activations = activations,
            picks = picks,
            attacks = attacks,
            chain = chain,
            record = record,
            replayAt = o.optJSONObject("replay")?.optInt("at") ?: 0,
            replayOf = o.optJSONObject("replay")?.optInt("of") ?: 0,
        )
    }
}
