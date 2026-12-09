package com.ygoengine

import java.io.Closeable
import java.io.File
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject

/**
 * The Yu-Gi-Oh! engine: best lines for a position, deck profiles and side plans.
 *
 * ```
 * val engine = YgoEngine.open(context)          // once; installs the asset pack on first run
 * val result = engine.analyze(request) { p -> progress = p.fraction }
 * ```
 *
 * Calls suspend on a background thread. Cancelling the calling coroutine stops the native
 * search; [cancel] instead stops it but still returns the results found so far.
 * One analysis runs at a time per engine; a second call waits for the first.
 */
class YgoEngine private constructor(private var handle: Long) : Closeable {

    companion object {
        /**
         * Before an error inside the engine ends the app, the engine appends a line to [path]:
         * the time (seconds), the engine call that was running and the error message.
         */
        fun crashFile(path: String) = YgoNative.crashFile(path)

        /**
         * Which calls (and answers) this Kotlin API expects of the native library. An app only
         * loads engine builds with the same number (engine/API_COMPAT): bump both when a native
         * call changes or goes away; adding calls doesn't need it.
         */
        const val API_COMPAT = 1

        /** The loaded library's git commit and API number, or null for a library older than this call. */
        fun nativeVersion(): Pair<String, Int>? = runCatching {
            val (sha, compat) = YgoNative.version().split('\t')
            sha to compat.trim().toInt()
        }.getOrNull()

        /** Loads the engine from a folder holding scripts.pack and the .tsv data files. Blocking. */
        fun open(packDir: File): YgoEngine {
            val h = YgoNative.create(packDir.absolutePath, packDir.absolutePath)
            val err = YgoNative.error(h)
            if (err.isNotEmpty()) {
                YgoNative.destroy(h)
                throw EngineException(err)
            }
            return YgoEngine(h)
        }
    }

    /** Finds your best lines and checks each end board against the opponent's next turn. */
    suspend fun analyze(request: AnalysisRequest, onProgress: ((Progress) -> Unit)? = null): AnalysisResult =
        Parse.analysis(Parse.checked(runNative(onProgress) { YgoNative.analyze(it, request.toJson().toString()) }))

    /** What a deck relies on, its key engine cards and its interruptions. Fast. */
    suspend fun profile(deck: EngineDeck): DeckProfile = withContext(Dispatchers.Default) {
        Parse.profile(Parse.checked(YgoNative.profile(live(), JSONObject().put("deck", deck.toJson()).toString())))
    }

    /**
     * Value-network training positions from a recorded game: [request] holds both decks, the
     * winner and the boards ([com.ygoengine] docs: Engine::replay_positions). Returns the
     * positions as JSON lines (the form tools/ml/train.py reads) and how many there are.
     */
    /**
     * Follows a YGO Omega replay in the rules core (engine/src/follow.h): [messages] are its duel
     * messages as the saving player got them, [decks] the players' lists when the replay keeps
     * them (main and extra, official passcodes). Gives how far it could follow the game and the
     * value-network training positions taken along the way (JSON lines, tools/ml).
     */
    suspend fun followReplay(
        messages: List<ByteArray>,
        decks: List<Pair<List<Long>, List<Long>>?>,
        game: String,
        perTurn: Int = 6,
        /** Also give the game as followed as a replay ([FollowResult.replay]) to watch and review. */
        wantReplay: Boolean = false,
        onProgress: ((Progress) -> Unit)? = null,
    ): FollowResult {
        val enc = java.util.Base64.getEncoder()
        val req = JSONObject()
            .put("messages", JSONArray(messages.map { enc.encodeToString(it) }))
            .put("decks", JSONArray(decks.map { d ->
                d?.let { JSONObject().put("main", JSONArray(it.first)).put("extra", JSONArray(it.second)) } ?: JSONObject.NULL
            }))
            .put("game", game)
            .put("per_turn", perTurn)
            .put("want_replay", wantReplay)
        val o = Parse.checked(runNative(onProgress) { YgoNative.followReplay(it, req.toString()) })
        return FollowResult(
            positions = o.optInt("positions"), jsonl = o.optString("jsonl"),
            events = o.optInt("events"), followed = o.optInt("followed"),
            turns = o.optInt("turns"), turnsFollowed = o.optInt("turns_followed"),
            complete = o.optBoolean("complete"), winner = o.optInt("winner", -1), stopped = o.optString("stopped"),
            replay = o.optJSONObject("replay")?.toString(),
            stopTurn = if (o.has("stop_turn")) o.optInt("stop_turn") else -1, stopNext = o.optString("stop_next"),
            followVersion = o.optInt("follow_version", 1),
        )
    }

    suspend fun replayPositions(request: JSONObject): Pair<String, Int> = withContext(Dispatchers.Default) {
        val o = Parse.checked(YgoNative.replayPositions(live(), request.toString()))
        o.optString("jsonl") to o.optInt("count")
    }

    /**
     * Side-deck plan for [mine] against [theirs], going first and going second.
     * With [simulateTurns] > 0 the engine first plays that many opening turns for the opponent
     * and rates your board breakers against what their boards actually contain (slower).
     */
    suspend fun side(
        mine: EngineDeck,
        theirs: EngineDeck,
        simulateTurns: Int = 0,
        iterationsPerTurn: Int = 400,
        onProgress: ((Progress) -> Unit)? = null,
    ): SideResult {
        val req = JSONObject()
            .put("mine", mine.toJson())
            .put("theirs", theirs.toJson())
            .put("simulate", simulateTurns)
            .put("iterations", iterationsPerTurn)
        return Parse.side(Parse.checked(runNative(onProgress) { YgoNative.side(it, req.toString()) }))
    }

    /**
     * Starts a duel between [first] (player 0, goes first) and [second] (player 1).
     * Close the returned duel before closing the engine.
     */
    suspend fun newDuel(
        first: EngineDeck,
        second: EngineDeck,
        seed: Long = System.nanoTime(),
        /** Combo pieces for each player's bot ([ReferenceResult.libraryJson]), or null. */
        libraries: List<String?> = listOf(null, null),
        /** The player a person controls (0 or 1), or -1 for bot vs bot. Their zone choices are asked. */
        human: Int = -1,
        /** Learned move policy for the bots' searches ([ReferenceResult.policyJson]), or null. */
        policy: String? = null,
        /** Per player, what is known about their deck from past games (the other bot uses it), or null. */
        knowledge: List<DeckKnowledge?> = listOf(null, null),
        /** Per player: replay choices the engine doesn't understand yet, followed by that player's bot. */
        imitate: List<List<Imitation>> = listOf(emptyList(), emptyList()),
        /** Per player: deck-guide advice for that player's bot, or null. */
        priorities: List<CardPriorities?> = listOf(null, null),
        /** Per player: the folder where that deck learned on this device ([learnDeck]), or null. */
        learned: List<java.io.File?> = listOf(null, null),
    ): LiveDuel =
        withContext(Dispatchers.Default) {
            val req = JSONObject()
                .put("decks", org.json.JSONArray().put(first.toJson()).put(second.toJson()))
                .put("seed", seed)
                .put("human", human)
                .put("libraries", org.json.JSONArray(libraries.map { l -> l?.let { org.json.JSONArray(it) } ?: JSONObject.NULL }))
                .put("policy", policy?.let { JSONObject(it) } ?: JSONObject.NULL)
                .put("knowledge", org.json.JSONArray(knowledge.map { it?.toJson() ?: JSONObject.NULL }))
                .put("imitate", org.json.JSONArray(imitate.map { l -> org.json.JSONArray(l.map { it.toJson() }) }))
                .put("priorities", org.json.JSONArray(priorities.map { it?.takeUnless { p -> p.isEmpty }?.toJson() ?: JSONObject.NULL }))
                .put("learned", org.json.JSONArray(learned.map { it?.path ?: JSONObject.NULL }))
            val d = YgoNative.liveCreate(live(), req.toString())
            if (d == 0L) throw EngineException(YgoNative.lastError().ifEmpty { "could not start the duel" })
            LiveDuel(d)
        }

    /**
     * A replay (the simulator's saved .json, or [FollowResult.replay]) rebuilt up to step [upto]
     * (its "responses", -1: all of them): a duel to look at, whose first state shows what that
     * step did ([DuelState.replayAt] / [DuelState.replayOf]). Close it when done. Throws when a
     * step can't be played any more (an engine that plays the game differently now).
     */
    suspend fun openReplay(replay: String, upto: Int): LiveDuel =
        kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.Default) {
            val req = JSONObject().put("replay", JSONObject(replay)).put("replay_to", upto)
            val d = YgoNative.liveCreate(live(), req.toString())
            if (d == 0L) throw EngineException(YgoNative.lastError().ifEmpty { "could not open the replay" })
            LiveDuel(d)
        }

    /**
     * The engine's review of a replay: at each decision of [players], the position searched as
     * that player saw it ([iterations] each), and what it would play next to what was played.
     */
    suspend fun reviewReplay(
        replay: String,
        players: List<Int> = listOf(0, 1),
        iterations: Int = 400,
        onProgress: ((Progress) -> Unit)? = null,
    ): ReplayReview {
        val req = JSONObject().put("task", "review").put("replay", JSONObject(replay))
            .put("players", JSONArray(players)).put("iterations", iterations)
        val text = runNative(onProgress) { YgoNative.analyze(it, req.toString()) }
        val o = runCatching { Parse.checked(text) }.getOrElse { e ->
            throw if (e.message.orEmpty().startsWith("deck must be")) EngineException("this engine can't review yet: update the engine") else e
        }
        if (!o.has("moments")) throw EngineException("this engine can't review yet: update the engine")
        val moments = o.optJSONArray("moments")?.let { a ->
            (0 until a.length()).map { i ->
                val m = a.getJSONObject(i)
                ReviewMoment(
                    step = m.optInt("step"), turn = m.optInt("turn"), player = m.optInt("player"), type = m.optString("type"),
                    played = m.optString("played"), playedMean = if (m.isNull("played_mean")) null else m.optDouble("played_mean"),
                    best = m.optString("best"), bestMean = m.optDouble("best_mean"), loss = m.optDouble("loss"),
                    top = m.optJSONArray("top")?.let { t ->
                        (0 until t.length()).map { k -> t.getJSONObject(k).let { x -> ReviewOption(x.optString("label"), x.optDouble("mean"), x.optInt("visits")) } }
                    } ?: emptyList(),
                )
            }
        } ?: emptyList()
        return ReplayReview(o.optInt("decisions"), o.optInt("reviewed"), o.optBoolean("cancelled"), moments)
    }

    /**
     * A duel played against the bot in the simulator, for the nightly training: its start
     * positions for self-play and the moves of [human] (0 or 1; the bot's are left out) judged by
     * the engine, as JSON lines ([SimLessons.jsonl]). [game]: a name for the duel, unique.
     */
    suspend fun simLessons(replay: String, human: Int, game: String): SimLessons {
        val req = JSONObject().put("task", "sims").put("replay", JSONObject(replay)).put("human", human).put("game", game)
        val text = runNative(null) { YgoNative.analyze(it, req.toString()) }
        val o = runCatching { Parse.checked(text) }.getOrElse { e ->
            throw if (e.message.orEmpty().startsWith("deck must be")) EngineException("this engine can't learn from duels yet: update the engine") else e
        }
        if (!o.has("jsonl")) throw EngineException("this engine can't learn from duels yet: update the engine")
        return SimLessons(o.optInt("starts"), o.optInt("examples"), o.optInt("judged"), o.optString("jsonl"))
    }

    /**
     * Reference end boards for [deck]: the engine plays [hands] random opening hands going first
     * (no opponent interaction) and keeps the best board for each. About [iterations] search
     * iterations per hand; 20 hands × 1500 takes a minute or two on a phone.
     */
    suspend fun reference(
        deck: EngineDeck,
        hands: Int = 20,
        iterations: Int = 1500,
        seed: Long = 1,
        /**
         * The move policy learned so far ([ReferenceResult.policyJson]), or null to start one. The
         * best line of every hand trains it further; the result carries the updated policy.
         */
        policy: String? = null,
        onProgress: ((Progress) -> Unit)? = null,
    ): ReferenceResult {
        val req = JSONObject().put("deck", deck.toJson()).put("hands", hands).put("iterations", iterations).put("seed", seed)
            .put("policy", policy?.let { JSONObject(it) } ?: JSONObject.NULL)
        return Parse.reference(runNative(onProgress) { YgoNative.reference(it, req.toString()) })
    }

    /**
     * Replays combos read from videos ([lines]) from their opening hands, going first with no
     * opponent interaction, and checks each by the real rules. Verified lines come back with
     * their combo pieces, and [VideoLinesResult.libraryJson] holds them merged, ready to pass
     * as `library` like a reference's pieces. A few seconds per line on a phone.
     */
    suspend fun videoLines(
        deck: EngineDeck,
        lines: List<VideoLineInput>,
        seconds: Double = 60.0,
        seed: Long = 1,
        /** The move policy learned so far, or null; verified lines train it (the result has the update). */
        policy: String? = null,
        /** > 0: also explain each line's choices ([VideoLineCheck.choices]), searching each alternative this much (200–300). */
        explain: Int = 0,
        onProgress: ((Progress) -> Unit)? = null,
    ): VideoLinesResult {
        val req = JSONObject().put("deck", deck.toJson()).put("seconds", seconds).put("seed", seed).put("explain", explain)
            .put("policy", policy?.let { JSONObject(it) } ?: JSONObject.NULL)
            .put("lines", JSONArray(lines.map { it.toJson() }))
        return Parse.videoLines(runNative(onProgress) { YgoNative.videoLines(it, req.toString()) })
    }

    /**
     * Combo tree for a going-first [hand]: the main line, then for each hand trap the opponent
     * is likely to hold (from [opponent]'s list, or the most played ones when it is null), where
     * it hurts most and your best continuation from there.
     */
    suspend fun comboTree(
        deck: EngineDeck,
        hand: List<Long>,
        opponent: EngineDeck? = null,
        iterations: Int = 1500,
        branchIterations: Int = 300,
        seed: Long = 1,
        /** Your deck's combo pieces ([ReferenceResult.libraryJson]), or null. */
        library: String? = null,
        /** Learned move policy ([ReferenceResult.policyJson]), or null. */
        policy: String? = null,
        /** Replay choices the engine doesn't understand yet, followed by the search. */
        imitate: List<Imitation> = emptyList(),
        onProgress: ((Progress) -> Unit)? = null,
    ): ComboTree {
        val req = JSONObject()
            .put("deck", deck.toJson())
            .put("hand", org.json.JSONArray(hand))
            .put("opponent", opponent?.toJson() ?: JSONObject.NULL)
            .put("iterations", iterations)
            .put("branch_iterations", branchIterations)
            .put("seed", seed)
            .put("library", library?.let { org.json.JSONArray(it) } ?: JSONObject.NULL)
            .put("imitate", org.json.JSONArray(imitate.map { it.toJson() }))
            .put("policy", policy?.let { JSONObject(it) } ?: JSONObject.NULL)
        return Parse.comboTree(runNative(onProgress) { YgoNative.comboTree(it, req.toString()) })
    }

    /**
     * A deck learns on this device for about [minutes] (engine learn.h): rounds of best-of-3 bot
     * matches against [opponents] (empty: the format's decks the nightly runs play), then a value
     * network and move policy trained on its games, kept when they predict held-out games better
     * and do at least as well in an arena on the same deals. Everything goes in [dir], which
     * [newDuel] and [analyze] take as `learned`. Blocks this engine for the whole session (use an
     * engine of its own); [cancel] or coroutine cancellation stops it, keeping what was learned.
     * Needs an engine from Nov 2026 on (older ones answer with an error).
     */
    suspend fun learnDeck(
        deck: EngineDeck,
        dir: java.io.File,
        minutes: Double,
        opponents: List<EngineDeck> = emptyList(),
        iterations: Int = 200,
        turns: Int = 12,
        library: String? = null,
        /** The format decks' opening books (<deck name>.json), for the format's decks among the opponents. */
        books: java.io.File? = null,
        onProgress: ((Progress) -> Unit)? = null,
    ): LearnReport {
        val req = JSONObject()
            .put("task", "learn")
            .put("deck", deck.toJson())
            .put("name", deck.name)
            .put("dir", dir.path)
            .put("minutes", minutes)
            .put("iterations", iterations)
            .put("turns", turns)
            .put("seed", System.nanoTime())
            .put("opponents", org.json.JSONArray(opponents.map { it.toJson() }))
            .put("library", library?.let { org.json.JSONArray(it) } ?: JSONObject.NULL)
            .put("books", books?.path ?: "")
        val text = runNative(onProgress) { YgoNative.analyze(it, req.toString()) }
        // an engine from before learning reads the request as an analysis without decks
        val o = runCatching { Parse.checked(text) }.getOrElse { e ->
            throw if (e.message.orEmpty().startsWith("deck must be")) EngineException("this engine can't learn yet: update the engine") else e
        }
        if (!o.has("rounds")) throw EngineException("this engine can't learn yet: update the engine")
        return LearnReport(
            o.optInt("games"), o.optInt("rounds"), o.optInt("kept_networks"), o.optInt("kept_policies"),
            o.optBoolean("cancelled"), o.optJSONObject("status")?.let { LearnStatus.parse(it) } ?: LearnStatus.read(dir),
        )
    }

    /**
     * The nightly learning's own self-play on this device (engine learn.h, "contribute"): two of
     * the format's decks at random, best of 3, with the format's network and policy and a deeper
     * search ([iterations], the nightly runners use 200 and 800). Every game goes to [dir]'s
     * positions.jsonl / policy_examples.jsonl as it ends. [pool]: the shared pool of combo pieces
     * (combo-pool.json's "pieces", JSON array), so the bots play the lines the nightly bots do.
     */
    suspend fun contributeGames(
        dir: java.io.File,
        minutes: Double,
        iterations: Int = 800,
        pool: String? = null,
        /** The format decks' opening books (<deck name>.json): going first, their settled lines, as the nightly bots. */
        books: java.io.File? = null,
        onProgress: ((Progress) -> Unit)? = null,
    ): SessionReport {
        val req = JSONObject().put("task", "contribute").put("dir", dir.path).put("minutes", minutes)
            .put("iterations", iterations).put("seed", System.nanoTime())
            .put("pool", pool?.let { runCatching { org.json.JSONArray(it) }.getOrNull() } ?: JSONObject.NULL)
            .put("books", books?.path ?: "")
        return session(req, onProgress)
    }

    /**
     * The nightly run's undecided new bots tested on this device (engine learn.h, "arena"): each
     * of [candidates] (the ml-data release's arena-candidates.json "parts": part, hash, model)
     * plays the format's games against the current bots, every deal twice with the seats swapped.
     * Each pair's score goes to [dir]'s arena_pairs.jsonl as it ends, for the next nightly run.
     */
    suspend fun testCandidates(
        dir: java.io.File,
        minutes: Double,
        candidates: org.json.JSONArray,
        iterations: Int = 200,
        turns: Int = 12,
        pool: String? = null,
        onProgress: ((Progress) -> Unit)? = null,
    ): SessionReport {
        val req = JSONObject().put("task", "arena").put("dir", dir.path).put("minutes", minutes).put("parts", candidates)
            .put("iterations", iterations).put("turns", turns).put("seed", System.nanoTime())
            .put("pool", pool?.let { runCatching { org.json.JSONArray(it) }.getOrNull() } ?: JSONObject.NULL)
        return session(req, onProgress)
    }

    /**
     * Deeper combo lines for the nightly pool (engine learn.h, "deepen"): [decks]' opening hands
     * (empty: the format's decks) searched with [iterations] each, [hands] at a time; each batch's
     * pieces are saved in [dir]/newpieces as soon as it is done.
     */
    suspend fun deepenLines(
        dir: java.io.File,
        minutes: Double,
        decks: List<EngineDeck> = emptyList(),
        hands: Int = 10,
        iterations: Int = 3000,
        onProgress: ((Progress) -> Unit)? = null,
    ): SessionReport {
        val req = JSONObject().put("task", "deepen").put("dir", dir.path).put("minutes", minutes)
            .put("hands", hands).put("iterations", iterations).put("seed", System.nanoTime())
            .put("decks", org.json.JSONArray(decks.map { it.toJson() }))
        return session(req, onProgress)
    }

    private suspend fun session(req: JSONObject, onProgress: ((Progress) -> Unit)?): SessionReport {
        val text = runNative(onProgress) { YgoNative.analyze(it, req.toString()) }
        val o = runCatching { Parse.checked(text) }.getOrElse { e ->
            throw if (e.message.orEmpty().startsWith("deck must be")) EngineException("this engine can't do this yet: update the engine") else e
        }
        if (!o.has("cancelled")) throw EngineException("this engine can't do this yet: update the engine")
        return SessionReport(
            games = o.optInt("games"), positions = o.optInt("positions"), hands = o.optInt("hands"),
            pieces = o.optInt("pieces"), cancelled = o.optBoolean("cancelled"), pairs = o.optInt("pairs"),
        )
    }

    /** Stops the running search early; the call returns what it found, with cancelled = true. */
    fun cancel() {
        if (handle != 0L) YgoNative.cancel(handle)
    }

    fun progress(): Progress {
        val parts = YgoNative.progress(live()).split('\t')
        return Progress(parts.getOrElse(0) { "" }, parts.getOrNull(1)?.toIntOrNull() ?: 0, parts.getOrNull(2)?.toIntOrNull() ?: 0)
    }

    /** Frees the native engine. A running job is cancelled first (this call then waits for it). */
    override fun close() {
        val h = handle
        handle = 0
        if (h != 0L) YgoNative.destroy(h)
    }

    private fun live(): Long {
        check(handle != 0L) { "engine is closed" }
        return handle
    }

    // Runs a blocking native call off the caller's thread, reporting progress on the caller's
    // dispatcher, and turns coroutine cancellation into a native cancel.
    private suspend fun runNative(onProgress: ((Progress) -> Unit)?, call: (Long) -> String): String = coroutineScope {
        val h = live()
        val work = async(Dispatchers.Default) { call(h) }
        val poller = onProgress?.let { report ->
            launch {
                while (work.isActive) {
                    report(progress())
                    delay(250)
                }
            }
        }
        try {
            work.await()
        } catch (e: CancellationException) {
            YgoNative.cancel(h)
            throw e
        } finally {
            poller?.cancel()
        }
    }
}
