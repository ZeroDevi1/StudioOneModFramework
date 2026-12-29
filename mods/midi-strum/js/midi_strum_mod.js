(function () {
    // ========================================================================
    // MIDI Strum — Cubase 16 风格 MIDI 扫弦 Mod
    // - Note Editor 顶栏原生可展开扫弦面板（EditAddIn: MusicOnly.AddInPanel）
    // - 原生 MusicEdit 参数弹窗（context.runDialog）+ 菜单/快捷键快捷命令
    // - 完整复刻 Cubase 16 参数：Note Starts (Strength/Slope/Position)、
    //   Note Ends (Strength/Slope)、Fixed Note Ends、Max. Spread、Reset Strum
    // - 增强功能：多和弦交替扫弦、力度斜率（Velocity Slope）、微随机人性化
    // - 默认非破坏模式（复用宿主 startQuantize / lengthQuantize / velocityQuantize），
    //   反复重调不累加误差，支持一键 Reset Strum 与 Freeze Strum
    // ========================================================================

    var MOD_ID = "midi-strum";
    var kMinNoteLength = 0.015625; // 1/256 拍，防止极短扫弦把音符压成 0 长度
    var kSlopeExponentBase = 2.4;  // 平滑且具乐感的加减速曲率基数

    // Max. Spread 选项（musical 拍数：1.0 = 四分音符，默认索引 3 = 1/32 = 0.125 拍）
    var kMaxSpreadBeats = [
        0.03125,          // 1/128
        0.0625,           // 1/64
        0.083333333333,   // 1/32T
        0.125,            // 1/32
        0.166666666667,   // 1/16T
        0.25,             // 1/16
        0.333333333333,   // 1/8T
        0.5,              // 1/8
        1.0,              // 1/4
        2.0               // 1/2
    ];
    var kMaxSpreadLabels = [
        "1/128", "1/64", "1/32T", "1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4", "1/2"
    ];

    // 和弦聚簇时间容差（默认索引 2 = 1/32 音符 = 0.125 拍，与 Cubase 16 一致）
    var kClusterTolerances = [0.03125, 0.0625, 0.125, 0.25];

    var kCmdDialog = "MIDI Strum: Strum Settings";
    var kCmdApply = "MIDI Strum: Apply Current Settings";
    var kCmdQuickDown = "MIDI Strum: Quick Downstroke";
    var kCmdQuickUp = "MIDI Strum: Quick Upstroke";
    var kCmdReset = "MIDI Strum: Reset Strum";

    function clampVel(v) {
        if (typeof v !== "number" || isNaN(v)) return 0.78;
        if (v < 0.05) return 0.05;
        if (v > 1.0) return 1.0;
        return v;
    }

    function getMaxSpreadBeats(idx) {
        var i = SomfRuntime.clampInt(idx, 0, kMaxSpreadBeats.length - 1, 3);
        return kMaxSpreadBeats[i];
    }

    function getClusterTolerance(svc) {
        var idx = svc && svc.state
            ? SomfRuntime.clampInt(svc.state.strumClusterTol, 0, kClusterTolerances.length - 1, 2)
            : 2;
        return kClusterTolerances[idx];
    }

    // ------------------------------------------------------------------------
    // 核心纯算法：Cubase 16 Slope 曲线 + Max. Spread 约束 + Position 锚点
    // ------------------------------------------------------------------------

    /**
     * 归一化斜率曲线 f(u; slopePct) in [0, 1], f(0)=0, f(1)=1:
     * - slopePct = 0: 线性等距
     * - slopePct > 0: 渐快（Accelerating：前期步长较大、后期步长收紧）
     * - slopePct < 0: 渐慢（Decelerating：前期步长紧凑、后期步长舒展）
     */
    function applySlopeCurve(u, slopePct) {
        if (u <= 0) return 0;
        if (u >= 1) return 1;
        var norm = Math.max(-1, Math.min(1, slopePct / 100.0));
        if (Math.abs(norm) < 1e-6) return u;
        var gamma = Math.pow(kSlopeExponentBase, Math.abs(norm));
        if (norm > 0) {
            return 1.0 - Math.pow(1.0 - u, gamma);
        }
        return Math.pow(u, gamma);
    }

    /**
     * 生成 N 个音符沿扫弦顺序的非负递增时间偏移 [0 .. totalSpan]，
     * 并严格保证任意相邻音符间距不超过 maxSpreadBeats（按比例缩放以保持曲线形态）。
     */
    function buildSpreadSeries(noteCount, absStrengthPct, slopePct, maxSpreadBeats) {
        var out = [];
        if (noteCount <= 1 || absStrengthPct <= 0 || maxSpreadBeats <= 0) {
            for (var z = 0; z < noteCount; z++) out.push(0);
            return out;
        }
        var strength = Math.min(1.0, Math.abs(absStrengthPct) / 100.0);
        var rawSpan = strength * (noteCount - 1) * maxSpreadBeats;
        for (var k = 0; k < noteCount; k++) {
            var u = k / (noteCount - 1);
            out.push(applySlopeCurve(u, slopePct) * rawSpan);
        }

        // 校验相邻间距，确保绝不超出 Max. Spread
        var maxStep = 0;
        for (var j = 1; j < noteCount; j++) {
            var step = out[j] - out[j - 1];
            if (step > maxStep) maxStep = step;
        }
        if (maxStep > maxSpreadBeats + 1e-9) {
            var scale = maxSpreadBeats / maxStep;
            for (var s = 0; s < noteCount; s++) {
                out[s] *= scale;
            }
        }
        return out;
    }

    /**
     * 对单个已按音高升序排列的和弦簇计算每个音符的目标 start / length / velocity（musical 拍）。
     * notes: [{ baseStart, baseLength, baseEnd, baseVelocity, pitch, ... }]
     * cfg: {
     *   noteStarts, startStrength, startSlope, startPos, fixedEnds,
     *   noteEnds, endStrength, endSlope,
     *   maxSpreadBeats, velSlope, humanize, directionSign, rng
     * }
     */
    function computeStrumForCluster(notes, cfg) {
        var n = notes.length;
        if (n === 0) return [];

        var rng = (typeof cfg.rng === "function") ? cfg.rng : Math.random;
        var dirSign = (cfg.directionSign === -1) ? -1 : 1;
        var effStartStr = (cfg.noteStarts ? (cfg.startStrength * dirSign) : 0);
        var effEndStr = (cfg.noteEnds ? (cfg.endStrength * dirSign) : 0);
        var maxSpread = Math.max(0.0078125, cfg.maxSpreadBeats || 0.125);
        var posNorm = Math.max(-1, Math.min(1, (cfg.startPos || 0) / 100.0));
        var velNorm = Math.max(-1, Math.min(1, (cfg.velSlope || 0) / 100.0));
        var humNorm = Math.max(0, Math.min(1, (cfg.humanize || 0) / 100.0));

        // 1. Note Starts 偏移
        var startSeries = (n >= 2 && Math.abs(effStartStr) > 0)
            ? buildSpreadSeries(n, Math.abs(effStartStr), cfg.startSlope || 0, maxSpread)
            : null;
        var totalStartSpan = startSeries ? startSeries[n - 1] : 0;
        // Position: +100% -> 锚定首扫音向后延；0% -> 居中；-100% -> 锚定尾扫音向前提前
        var startAnchorShift = ((1.0 - posNorm) * 0.5) * totalStartSpan;
        var startUpstroke = (effStartStr < 0);

        // 2. Note Ends 偏移（仅在 Note Ends 启用时生效）
        // Cubase 16 规范：正值 -> 低音先收（更早结束）；负值 -> 高音先收（更早结束）
        var endSeries = (n >= 2 && cfg.noteEnds && Math.abs(effEndStr) > 0)
            ? buildSpreadSeries(n, Math.abs(effEndStr), cfg.endSlope || 0, maxSpread)
            : null;
        var totalEndSpan = endSeries ? endSeries[n - 1] : 0;
        var endHigherFirst = (effEndStr < 0);

        // 3. 力度斜率顺序：跟随起点扫弦方向（若起点强度为 0，默认由低到高）
        var velUpstroke = (effStartStr < 0) || (effStartStr === 0 && dirSign < 0);

        var maxTimeJitter = Math.min(0.025, maxSpread * 0.25) * humNorm;
        var maxVelJitter = 0.08 * humNorm;

        var results = [];
        for (var i = 0; i < n; i++) {
            var item = notes[i];
            var startOrder = startUpstroke ? (n - 1 - i) : i;
            var startOffset = startSeries ? (startSeries[startOrder] - startAnchorShift) : 0;

            var timeJitter = (maxTimeJitter > 0) ? ((rng() * 2.0 - 1.0) * maxTimeJitter) : 0;
            var targetStart = item.baseStart + startOffset + timeJitter;
            if (targetStart < 0) targetStart = 0;

            var targetLength = item.baseLength;
            if (cfg.noteEnds) {
                var releaseOrder = endHigherFirst ? (n - 1 - i) : i;
                // releaseOrder = 0（最先收尾）回缩 -totalEndSpan；releaseOrder = n-1（最后收尾）保持 baseEnd
                var endPullBack = endSeries ? (totalEndSpan - endSeries[releaseOrder]) : 0;
                var targetEnd = item.baseEnd - endPullBack;
                targetLength = Math.max(kMinNoteLength, targetEnd - targetStart);
            } else if (cfg.noteStarts && cfg.fixedEnds) {
                // Cubase 16 Fixed Note Ends：保持各音符原始尾部对齐
                targetLength = Math.max(kMinNoteLength, item.baseEnd - targetStart);
            } else {
                targetLength = Math.max(kMinNoteLength, item.baseLength);
            }

            var targetVel = item.baseVelocity;
            if (n >= 2 && Math.abs(velNorm) > 1e-6) {
                var velOrder = velUpstroke ? (n - 1 - i) : i;
                var uVel = velOrder / (n - 1);
                targetVel += (uVel - 0.5) * velNorm * 0.60;
            }
            if (maxVelJitter > 0) {
                targetVel += (rng() * 2.0 - 1.0) * maxVelJitter;
            }
            targetVel = clampVel(targetVel);

            results.push({
                item: item,
                start: targetStart,
                length: targetLength,
                velocity: targetVel
            });
        }
        return results;
    }

    // ------------------------------------------------------------------------
    // 宿主 MIDI 事件采集、聚簇、写回与重置
    // ------------------------------------------------------------------------
    function readBaseNoteItem(ev, nonDestructive, seqIndex) {
        var startTime = null;
        var lengthTime = null;
        try { startTime = ev.startTime ? ev.startTime.clone() : null; } catch (e1) {}
        try { lengthTime = ev.lengthTime ? ev.lengthTime.clone() : null; } catch (e2) {}

        var startQ = 0;
        var lengthQ = 0;
        var velQ = 0;
        try { if (typeof ev.startQuantize === "number") startQ = ev.startQuantize; } catch (e3) {}
        try { if (typeof ev.lengthQuantize === "number") lengthQ = ev.lengthQuantize; } catch (e4) {}
        try { if (typeof ev.velocityQuantize === "number") velQ = ev.velocityQuantize; } catch (e5) {}

        var rawStart = (startTime && typeof startTime.musical === "number")
            ? startTime.musical
            : (typeof ev.start === "number" ? ev.start : 0);
        var rawLength = (lengthTime && typeof lengthTime.musical === "number")
            ? lengthTime.musical
            : (typeof ev.length === "number" ? ev.length : 0.25);
        if (!(rawLength > 0)) rawLength = 0.25;

        var rawVel = (typeof ev.velocity === "number") ? ev.velocity : 0.78;

        var baseStartTime = startTime ? startTime.clone() : null;
        var baseLengthTime = lengthTime ? lengthTime.clone() : null;
        var baseStart = rawStart;
        var baseLength = rawLength;
        var baseVel = rawVel;

        if (nonDestructive) {
            if (baseStartTime && Math.abs(startQ) > 1e-9) {
                try {
                    baseStartTime.time = baseStartTime.time + startQ;
                    baseStart = baseStartTime.musical;
                } catch (e6) {}
            }
            if (baseLengthTime && Math.abs(lengthQ) > 1e-9) {
                try {
                    baseLengthTime.time = baseLengthTime.time + lengthQ;
                    baseLength = baseLengthTime.musical;
                } catch (e7) {}
            }
            if (!(baseLength > 0)) baseLength = rawLength;
            if (Math.abs(velQ) > 1e-9) {
                baseVel = clampVel(rawVel + velQ);
            }
        }

        return {
            event: ev,
            seq: seqIndex,
            pitch: Math.round(ev.pitch || 0),
            rawStart: rawStart,
            rawLength: rawLength,
            rawVelocity: rawVel,
            hasQuantizeOffset: (Math.abs(startQ) > 1e-7 || Math.abs(lengthQ) > 1e-7 || Math.abs(velQ) > 1e-6),
            baseStartTime: baseStartTime,
            baseLengthTime: baseLengthTime,
            baseStart: baseStart,
            baseLength: baseLength,
            baseEnd: baseStart + baseLength,
            baseVelocity: clampVel(baseVel)
        };
    }

    function collectNotes(context, nonDestructive) {
        if (!context || !context.iterator || !context.functions) return [];
        var it = context.iterator;
        var list = [];
        var seq = 0;
        try {
            if (typeof it.first === "function") it.first();
            while (!it.done()) {
                var ev = it.next();
                if (!ev) continue;
                list.push(readBaseNoteItem(ev, nonDestructive, seq++));
            }
        } catch (e) {
            SomfRuntime.log("[MidiStrum] collectNotes failed: " + e);
        }

        list.sort(function (a, b) {
            if (Math.abs(a.baseStart - b.baseStart) > 1e-6) return a.baseStart - b.baseStart;
            if (a.pitch !== b.pitch) return a.pitch - b.pitch;
            return a.seq - b.seq;
        });
        return list;
    }

    function clusterNotes(notes, tolerance) {
        if (!notes || notes.length === 0) return [];
        var tol = (typeof tolerance === "number" && tolerance >= 0) ? tolerance : 0.125;
        var clusters = [];
        var current = [notes[0]];
        var anchor = notes[0].baseStart;

        function sortClusterByPitch(arr) {
            arr.sort(function (a, b) {
                if (a.pitch !== b.pitch) return a.pitch - b.pitch;
                if (Math.abs(a.baseStart - b.baseStart) > 1e-6) return a.baseStart - b.baseStart;
                return a.seq - b.seq;
            });
            return arr;
        }

        for (var i = 1; i < notes.length; i++) {
            var item = notes[i];
            if (item.baseStart - anchor <= tol + 1e-6) {
                current.push(item);
            } else {
                clusters.push(sortClusterByPitch(current));
                current = [item];
                anchor = item.baseStart;
            }
        }
        clusters.push(sortClusterByPitch(current));
        return clusters;
    }

    function commitNoteResult(functions, res, nonDestructive) {
        var item = res.item;
        var ev = item.event;
        if (nonDestructive && typeof functions.quantizeEvent === "function" && item.baseStartTime && item.baseLengthTime) {
            var sTime = item.baseStartTime.clone();
            var lTime = item.baseLengthTime.clone();
            sTime.musical = res.start;
            lTime.musical = res.length;
            functions.quantizeEvent(ev, sTime, lTime, res.velocity);
            return;
        }

        // 直接改写模式（支持 musical / seconds 时间基自动换算）
        var targetLenVal = res.length;
        var targetStartVal = res.start;
        if (item.baseStartTime && item.baseLengthTime) {
            try {
                var stObj = item.baseStartTime.clone();
                stObj.musical = res.start;
                if (typeof stObj.time === "number") targetStartVal = stObj.time;
            } catch (e1) {}
            try {
                var lnObj = item.baseLengthTime.clone();
                lnObj.musical = res.length;
                if (typeof lnObj.time === "number") targetLenVal = lnObj.time;
            } catch (e2) {}
        }

        if (Math.abs(res.length - item.rawLength) > 1e-7) {
            functions.resizeEvent(ev, targetLenVal);
        }
        if (Math.abs(res.start - item.rawStart) > 1e-7) {
            functions.moveEvent(ev, targetStartVal);
        }
        if (Math.abs(res.velocity - item.rawVelocity) > 1e-5) {
            functions.modifyVelocity(ev, res.velocity);
        }
    }

    function readConfigFromState(svc, overrides) {
        var st = (svc && svc.state) ? svc.state : {};
        var cfg = {
            noteStarts: st.strumNoteStarts !== false,
            startStrength: SomfRuntime.clampInt(st.strumStartStrength, -100, 100, 35),
            startSlope: SomfRuntime.clampInt(st.strumStartSlope, -100, 100, 0),
            startPos: SomfRuntime.clampInt(st.strumStartPos, -100, 100, 100),
            fixedEnds: st.strumFixedEnds !== false,
            noteEnds: !!st.strumNoteEnds,
            endStrength: SomfRuntime.clampInt(st.strumEndStrength, -100, 100, 0),
            endSlope: SomfRuntime.clampInt(st.strumEndSlope, -100, 100, 0),
            maxSpreadIdx: SomfRuntime.clampInt(st.strumMaxSpread, 0, kMaxSpreadBeats.length - 1, 3),
            maxSpreadBeats: getMaxSpreadBeats(st.strumMaxSpread),
            alternate: !!st.strumAlternate,
            velSlope: SomfRuntime.clampInt(st.strumVelSlope, -100, 100, 0),
            humanize: SomfRuntime.clampInt(st.strumHumanize, 0, 100, 0),
            nonDestructive: st.strumNonDestructive !== false
        };
        if (overrides) {
            for (var k in overrides) {
                if (overrides.hasOwnProperty(k)) cfg[k] = overrides[k];
            }
            if (overrides.maxSpreadIdx !== undefined) {
                cfg.maxSpreadBeats = getMaxSpreadBeats(overrides.maxSpreadIdx);
            }
        }
        return cfg;
    }

    function runStrumApply(context, svc, cfg) {
        if (!context || !context.functions) return Host.Results.kResultFailed;
        var notes = collectNotes(context, cfg.nonDestructive);
        if (notes.length === 0) return Host.Results.kResultOk;

        var tol = getClusterTolerance(svc);
        var clusters = clusterNotes(notes, tol);
        var processedChords = 0;

        for (var c = 0; c < clusters.length; c++) {
            var cl = clusters[c];
            if (cl.length < 2) continue;
            var dirSign = (cfg.alternate && (c % 2 === 1)) ? -1 : 1;
            var clusterCfg = {
                noteStarts: cfg.noteStarts,
                startStrength: cfg.startStrength,
                startSlope: cfg.startSlope,
                startPos: cfg.startPos,
                fixedEnds: cfg.fixedEnds,
                noteEnds: cfg.noteEnds,
                endStrength: cfg.endStrength,
                endSlope: cfg.endSlope,
                maxSpreadBeats: cfg.maxSpreadBeats,
                velSlope: cfg.velSlope,
                humanize: cfg.humanize,
                directionSign: dirSign
            };
            var results = computeStrumForCluster(cl, clusterCfg);
            for (var r = 0; r < results.length; r++) {
                commitNoteResult(context.functions, results[r], cfg.nonDestructive);
            }
            processedChords++;
        }

        SomfRuntime.log("[MidiStrum] Applied to " + processedChords + " chord(s), mode=" +
            (cfg.nonDestructive ? "non-destructive" : "direct") +
            ", startStr=" + cfg.startStrength + ", maxSpread=" + kMaxSpreadLabels[cfg.maxSpreadIdx]);
        return Host.Results.kResultOk;
    }

    function runStrumReset(context, svc) {
        if (!context || !context.functions) return Host.Results.kResultFailed;
        var notes = collectNotes(context, true);
        if (notes.length === 0) return Host.Results.kResultOk;

        var anyQuantizeOffset = false;
        for (var i = 0; i < notes.length; i++) {
            if (notes[i].hasQuantizeOffset) {
                anyQuantizeOffset = true;
                break;
            }
        }

        if (anyQuantizeOffset && typeof context.functions.quantizeEvent === "function") {
            // 1. 优先精确还原宿主非破坏偏移槽（startQuantize / lengthQuantize / velocityQuantize）
            for (var j = 0; j < notes.length; j++) {
                var item = notes[j];
                if (!item.baseStartTime || !item.baseLengthTime) continue;
                context.functions.quantizeEvent(
                    item.event,
                    item.baseStartTime,
                    item.baseLengthTime,
                    item.baseVelocity
                );
            }
            SomfRuntime.log("[MidiStrum] Reset " + notes.length + " note(s) via native timing slots.");
            return Host.Results.kResultOk;
        }

        // 2. 回退：若为直接改写模式或手工错开的扫弦，按最大容差将同组和弦重新对齐到每组最早起音
        var fallbackTol = Math.max(getClusterTolerance(svc), getMaxSpreadBeats(svc && svc.state ? svc.state.strumMaxSpread : 3));
        var directNotes = collectNotes(context, false);
        var clusters = clusterNotes(directNotes, fallbackTol);
        var fixedEnds = !!(svc && svc.state && svc.state.strumFixedEnds !== false);
        for (var c = 0; c < clusters.length; c++) {
            var cl = clusters[c];
            if (cl.length < 2) continue;
            var minStart = cl[0].baseStart;
            for (var k = 1; k < cl.length; k++) {
                if (cl[k].baseStart < minStart) minStart = cl[k].baseStart;
            }
            for (var m = 0; m < cl.length; m++) {
                var it = cl[m];
                var newLen = fixedEnds ? Math.max(kMinNoteLength, it.baseEnd - minStart) : it.baseLength;
                commitNoteResult(context.functions, {
                    item: it,
                    start: minStart,
                    length: newLen,
                    velocity: it.rawVelocity
                }, false);
            }
        }
        SomfRuntime.log("[MidiStrum] Realigned " + clusters.length + " chord cluster(s) directly.");
        return Host.Results.kResultOk;
    }

    function runStrumFreeze(context) {
        if (!context || !context.iterator || !context.functions) return Host.Results.kResultFailed;
        var it = context.iterator;
        var functions = context.functions;
        var count = 0;
        if (typeof it.first === "function") it.first();
        while (!it.done()) {
            var ev = it.next();
            if (!ev) continue;
            try {
                if (typeof functions.freezeQuantize === "function") functions.freezeQuantize(ev);
            } catch (e1) {}
            try {
                if (typeof functions.freezeVelocity === "function") functions.freezeVelocity(ev);
            } catch (e2) {}
            count++;
        }
        SomfRuntime.log("[MidiStrum] Froze offsets on " + count + " note(s).");
        return Host.Results.kResultOk;
    }

    function guardModEnabled(svc) {
        if (!SomfRuntime.isModEnabled(MOD_ID)) {
            SomfRuntime.log("[MidiStrum] Mod is disabled in Options.");
            return false;
        }
        return true;
    }

    // ------------------------------------------------------------------------
    // 从顶栏 EditAddIn 面板触发 MusicEdit 命令（走原生 Undo 与选区上下文）
    // ------------------------------------------------------------------------
    function dispatchMusicCommand(cmdName) {
        try {
            if (Host && Host.Objects && Host.Objects.getObjectByUrl) {
                var ed = Host.Objects.getObjectByUrl("studioapp/DocumentManager/ActiveDocument/Editor/MusicEditor");
                if (ed && typeof ed.interpretCommand === "function") {
                    if (ed.interpretCommand("Musical Functions", cmdName)) {
                        return true;
                    }
                }
            }
        } catch (e1) {}
        try {
            if (Host && Host.GUI && Host.GUI.Commands && typeof Host.GUI.Commands.interpretCommand === "function") {
                Host.GUI.Commands.interpretCommand("Musical Functions", cmdName, false);
                return true;
            }
        } catch (e2) {
            SomfRuntime.log("[MidiStrum] dispatchMusicCommand '" + cmdName + "' failed: " + e2);
        }
        return false;
    }

    // ------------------------------------------------------------------------
    // 原生 MusicEdit 弹窗任务（IEditTask + IParamObserver + context.runDialog）
    // ------------------------------------------------------------------------
    function MidiStrumDialogTask(svc) {
        this.svc = svc;
        this._syncing = false;
        this.interfaces = [Host.Interfaces.IEditTask, Host.Interfaces.IParamObserver];
    }

    MidiStrumDialogTask.prototype.prepareEdit = function (context) {
        var svc = this.svc || SomfRuntime.getLiveService();
        this.svc = svc;
        if (!guardModEnabled(svc)) return Host.Results.kResultFailed;

        var parameters = context && context.parameters;
        if (!parameters) return Host.Results.kResultFailed;
        var cfg = readConfigFromState(svc);

        this._syncing = true;
        try {
            this.NoteStarts = parameters.addParam("NoteStarts");
            this.NoteStarts.default = true;
            this.NoteStarts.value = !!cfg.noteStarts;

            this.StartStrength = parameters.addInteger(-100, 100, "StartStrength");
            this.StartStrength.default = 35;
            this.StartStrength.value = cfg.startStrength;

            this.StartSlope = parameters.addInteger(-100, 100, "StartSlope");
            this.StartSlope.default = 0;
            this.StartSlope.value = cfg.startSlope;

            this.StartPosition = parameters.addInteger(-100, 100, "StartPosition");
            this.StartPosition.default = 100;
            this.StartPosition.value = cfg.startPos;

            this.FixedNoteEnds = parameters.addParam("FixedNoteEnds");
            this.FixedNoteEnds.default = true;
            this.FixedNoteEnds.value = !!cfg.fixedEnds && !cfg.noteEnds;

            this.MaxSpread = parameters.addList("MaxSpread");
            for (var i = 0; i < kMaxSpreadLabels.length; i++) {
                this.MaxSpread.appendString(kMaxSpreadLabels[i]);
            }
            this.MaxSpread.default = 3;
            this.MaxSpread.value = cfg.maxSpreadIdx;

            this.NoteEnds = parameters.addParam("NoteEnds");
            this.NoteEnds.default = false;
            this.NoteEnds.value = !!cfg.noteEnds;

            this.EndStrength = parameters.addInteger(-100, 100, "EndStrength");
            this.EndStrength.default = 0;
            this.EndStrength.value = cfg.endStrength;

            this.EndSlope = parameters.addInteger(-100, 100, "EndSlope");
            this.EndSlope.default = 0;
            this.EndSlope.value = cfg.endSlope;

            this.Alternate = parameters.addParam("Alternate");
            this.Alternate.default = false;
            this.Alternate.value = !!cfg.alternate;

            this.VelSlope = parameters.addInteger(-100, 100, "VelSlope");
            this.VelSlope.default = 0;
            this.VelSlope.value = cfg.velSlope;

            this.Humanize = parameters.addInteger(0, 100, "Humanize");
            this.Humanize.default = 0;
            this.Humanize.value = cfg.humanize;

            this.NonDestructive = parameters.addParam("NonDestructive");
            this.NonDestructive.default = true;
            this.NonDestructive.value = !!cfg.nonDestructive;
        } finally {
            this._syncing = false;
        }

        var formName = SomfRuntime.isZh() ? "SomfMidiStrumDialogZh" : "SomfMidiStrumDialogEn";
        return context.runDialog(formName, SomfRuntime.PACKAGE_ID);
    };

    MidiStrumDialogTask.prototype.paramChanged = function (param) {
        if (this._syncing || !param) return;
        this._syncing = true;
        try {
            if (param === this.StartStrength && this.StartStrength.value !== 0 && this.NoteStarts) {
                this.NoteStarts.value = true;
            } else if (param === this.EndStrength && this.EndStrength.value !== 0 && this.NoteEnds) {
                this.NoteEnds.value = true;
                if (this.FixedNoteEnds) this.FixedNoteEnds.value = false;
            } else if (param === this.NoteEnds && this.NoteEnds.value && this.FixedNoteEnds) {
                this.FixedNoteEnds.value = false;
            } else if (param === this.FixedNoteEnds && this.FixedNoteEnds.value) {
                if (this.NoteEnds) this.NoteEnds.value = false;
                if (this.NoteStarts) this.NoteStarts.value = true;
            }
        } finally {
            this._syncing = false;
        }
    };

    MidiStrumDialogTask.prototype.performEdit = function (context) {
        var svc = this.svc || SomfRuntime.getLiveService();
        if (!guardModEnabled(svc)) return Host.Results.kResultOk;

        var spreadIdx = SomfRuntime.clampInt(this.MaxSpread ? this.MaxSpread.value : 3, 0, kMaxSpreadBeats.length - 1, 3);
        var cfg = {
            noteStarts: !!(this.NoteStarts && this.NoteStarts.value),
            startStrength: SomfRuntime.clampInt(this.StartStrength ? this.StartStrength.value : 35, -100, 100, 35),
            startSlope: SomfRuntime.clampInt(this.StartSlope ? this.StartSlope.value : 0, -100, 100, 0),
            startPos: SomfRuntime.clampInt(this.StartPosition ? this.StartPosition.value : 100, -100, 100, 100),
            fixedEnds: !!(this.FixedNoteEnds && this.FixedNoteEnds.value),
            noteEnds: !!(this.NoteEnds && this.NoteEnds.value),
            endStrength: SomfRuntime.clampInt(this.EndStrength ? this.EndStrength.value : 0, -100, 100, 0),
            endSlope: SomfRuntime.clampInt(this.EndSlope ? this.EndSlope.value : 0, -100, 100, 0),
            maxSpreadIdx: spreadIdx,
            maxSpreadBeats: getMaxSpreadBeats(spreadIdx),
            alternate: !!(this.Alternate && this.Alternate.value),
            velSlope: SomfRuntime.clampInt(this.VelSlope ? this.VelSlope.value : 0, -100, 100, 0),
            humanize: SomfRuntime.clampInt(this.Humanize ? this.Humanize.value : 0, 0, 100, 0),
            nonDestructive: !!(this.NonDestructive && this.NonDestructive.value)
        };

        // 确认执行后同步回全局状态与顶栏面板，保证两端参数始终一致
        if (svc && svc.state) {
            svc.state.strumNoteStarts = cfg.noteStarts;
            svc.state.strumStartStrength = cfg.startStrength;
            svc.state.strumStartSlope = cfg.startSlope;
            svc.state.strumStartPos = cfg.startPos;
            svc.state.strumFixedEnds = cfg.fixedEnds;
            svc.state.strumNoteEnds = cfg.noteEnds;
            svc.state.strumEndStrength = cfg.endStrength;
            svc.state.strumEndSlope = cfg.endSlope;
            svc.state.strumMaxSpread = cfg.maxSpreadIdx;
            svc.state.strumAlternate = cfg.alternate;
            svc.state.strumVelSlope = cfg.velSlope;
            svc.state.strumHumanize = cfg.humanize;
            svc.state.strumNonDestructive = cfg.nonDestructive;
            svc.persistState(true);
            svc.syncAllParamsFromState();
        }

        return runStrumApply(context, svc, cfg);
    };

    // ------------------------------------------------------------------------
    // Note Editor 顶栏 EditAddIn 组件外壳（UI 控件直连 object://StudioOneModFramework）
    // ------------------------------------------------------------------------
    function MidiStrumAddInComponent() {
        var baseIfaces = (MidiStrumAddInComponent.prototype.interfaces || []).slice();
        if (baseIfaces.indexOf(Host.Interfaces.IViewStateHandler) < 0) {
            baseIfaces.push(Host.Interfaces.IViewStateHandler);
        }
        this.interfaces = baseIfaces;
    }
    MidiStrumAddInComponent.prototype = new CCL.JS.Component();

    MidiStrumAddInComponent.prototype.initialize = function (context) {
        CCL.JS.Component.prototype.initialize.call(this, context);
        SomfRuntime.ensureOverlayThemeLoaded();
        var frameTitleParam = this.paramList.addString("frameTitle");
        frameTitleParam.value = SomfRuntime.isZh() ? "MIDI 扫弦" : "MIDI Strum";
        return Host.Results.kResultOk;
    };

    MidiStrumAddInComponent.prototype.terminate = function () {
        return CCL.JS.Component.prototype.terminate.call(this);
    };

    MidiStrumAddInComponent.prototype.saveViewState = function () {
        return true;
    };

    MidiStrumAddInComponent.prototype.loadViewState = function () {
        return true;
    };

    // 导出纯算法引擎供外部复用与离线核验
    SomfRuntime.midiStrumEngine = {
        kMaxSpreadBeats: kMaxSpreadBeats,
        kMaxSpreadLabels: kMaxSpreadLabels,
        applySlopeCurve: applySlopeCurve,
        buildSpreadSeries: buildSpreadSeries,
        clusterNotes: clusterNotes,
        computeStrumForCluster: computeStrumForCluster
    };

    // ------------------------------------------------------------------------
    // 注册 Mod（零核心代码入侵）
    // ------------------------------------------------------------------------
    SomfRuntime.registerMod({
        id: MOD_ID,
        name: "MIDI Strum",
        localizedNameZh: "MIDI 扫弦",
        defaultState: {
            strumNoteStarts: true,
            strumStartStrength: 35,
            strumStartSlope: 0,
            strumStartPos: 100,
            strumFixedEnds: true,
            strumNoteEnds: false,
            strumEndStrength: 0,
            strumEndSlope: 0,
            strumMaxSpread: 3,
            strumAlternate: false,
            strumVelSlope: 0,
            strumHumanize: 0,
            strumClusterTol: 2,
            strumNonDestructive: true
        },

        onLoadState: function (kv, svc) {
            if (kv.strum_note_starts !== undefined) svc.state.strumNoteStarts = SomfRuntime.parseBool(kv.strum_note_starts, true);
            if (kv.strum_start_strength !== undefined) svc.state.strumStartStrength = SomfRuntime.clampInt(kv.strum_start_strength, -100, 100, 35);
            if (kv.strum_start_slope !== undefined) svc.state.strumStartSlope = SomfRuntime.clampInt(kv.strum_start_slope, -100, 100, 0);
            if (kv.strum_start_pos !== undefined) svc.state.strumStartPos = SomfRuntime.clampInt(kv.strum_start_pos, -100, 100, 100);
            if (kv.strum_fixed_ends !== undefined) svc.state.strumFixedEnds = SomfRuntime.parseBool(kv.strum_fixed_ends, true);
            if (kv.strum_note_ends !== undefined) svc.state.strumNoteEnds = SomfRuntime.parseBool(kv.strum_note_ends, false);
            if (kv.strum_end_strength !== undefined) svc.state.strumEndStrength = SomfRuntime.clampInt(kv.strum_end_strength, -100, 100, 0);
            if (kv.strum_end_slope !== undefined) svc.state.strumEndSlope = SomfRuntime.clampInt(kv.strum_end_slope, -100, 100, 0);
            if (kv.strum_max_spread !== undefined) svc.state.strumMaxSpread = SomfRuntime.clampInt(kv.strum_max_spread, 0, kMaxSpreadBeats.length - 1, 3);
            if (kv.strum_alternate !== undefined) svc.state.strumAlternate = SomfRuntime.parseBool(kv.strum_alternate, false);
            if (kv.strum_vel_slope !== undefined) svc.state.strumVelSlope = SomfRuntime.clampInt(kv.strum_vel_slope, -100, 100, 0);
            if (kv.strum_humanize !== undefined) svc.state.strumHumanize = SomfRuntime.clampInt(kv.strum_humanize, 0, 100, 0);
            if (kv.strum_cluster_tol !== undefined) svc.state.strumClusterTol = SomfRuntime.clampInt(kv.strum_cluster_tol, 0, kClusterTolerances.length - 1, 2);
            if (kv.strum_non_destructive !== undefined) svc.state.strumNonDestructive = SomfRuntime.parseBool(kv.strum_non_destructive, true);
        },

        onSerializeState: function (svc) {
            return {
                strum_note_starts: svc.state.strumNoteStarts ? 1 : 0,
                strum_start_strength: svc.state.strumStartStrength,
                strum_start_slope: svc.state.strumStartSlope,
                strum_start_pos: svc.state.strumStartPos,
                strum_fixed_ends: svc.state.strumFixedEnds ? 1 : 0,
                strum_note_ends: svc.state.strumNoteEnds ? 1 : 0,
                strum_end_strength: svc.state.strumEndStrength,
                strum_end_slope: svc.state.strumEndSlope,
                strum_max_spread: svc.state.strumMaxSpread,
                strum_alternate: svc.state.strumAlternate ? 1 : 0,
                strum_vel_slope: svc.state.strumVelSlope,
                strum_humanize: svc.state.strumHumanize,
                strum_cluster_tol: svc.state.strumClusterTol,
                strum_non_destructive: svc.state.strumNonDestructive ? 1 : 0
            };
        },

        onInit: function (svc) {
            var zh = SomfRuntime.isZh();
            var store = {};
            svc.modStore.midiStrum = store;

            function bindBoolParam(name, stateKey, defVal, onAfter) {
                var p = svc.paramList.addParam(name);
                p.default = defVal;
                p.value = !!svc.state[stateKey];
                store[name] = p;
                svc.bindParam(name, function (param) {
                    svc.state[stateKey] = !!param.value;
                    if (typeof onAfter === "function") onAfter(svc.state[stateKey]);
                    svc.persistState(true);
                });
                return p;
            }

            function bindIntParam(name, stateKey, minVal, maxVal, defVal, onAfter) {
                var p = svc.paramList.addInteger(minVal, maxVal, name);
                p.default = defVal;
                p.value = SomfRuntime.clampInt(svc.state[stateKey], minVal, maxVal, defVal);
                store[name] = p;
                svc.bindParam(name, function (param) {
                    svc.state[stateKey] = SomfRuntime.clampInt(param.value, minVal, maxVal, defVal);
                    if (typeof onAfter === "function") onAfter(svc.state[stateKey]);
                    svc.persistState(true);
                });
                return p;
            }

            bindBoolParam("strumNoteStarts", "strumNoteStarts", true);
            bindIntParam("strumStartStrength", "strumStartStrength", -100, 100, 35, function (v) {
                if (v !== 0 && !svc.state.strumNoteStarts) {
                    svc.state.strumNoteStarts = true;
                    svc.syncSilent(function () { store.strumNoteStarts.value = true; });
                }
            });
            bindIntParam("strumStartSlope", "strumStartSlope", -100, 100, 0);
            bindIntParam("strumStartPos", "strumStartPos", -100, 100, 100);
            bindBoolParam("strumFixedEnds", "strumFixedEnds", true, function (on) {
                if (on && svc.state.strumNoteEnds) {
                    svc.state.strumNoteEnds = false;
                    svc.syncSilent(function () { store.strumNoteEnds.value = false; });
                }
            });

            bindBoolParam("strumNoteEnds", "strumNoteEnds", false, function (on) {
                if (on && svc.state.strumFixedEnds) {
                    svc.state.strumFixedEnds = false;
                    svc.syncSilent(function () { store.strumFixedEnds.value = false; });
                }
            });
            bindIntParam("strumEndStrength", "strumEndStrength", -100, 100, 0, function (v) {
                if (v !== 0 && !svc.state.strumNoteEnds) {
                    svc.state.strumNoteEnds = true;
                    svc.state.strumFixedEnds = false;
                    svc.syncSilent(function () {
                        store.strumNoteEnds.value = true;
                        store.strumFixedEnds.value = false;
                    });
                }
            });
            bindIntParam("strumEndSlope", "strumEndSlope", -100, 100, 0);

            store.strumMaxSpread = svc.paramList.addList("strumMaxSpread");
            for (var i = 0; i < kMaxSpreadLabels.length; i++) {
                store.strumMaxSpread.appendString(kMaxSpreadLabels[i]);
            }
            store.strumMaxSpread.default = 3;
            store.strumMaxSpread.value = SomfRuntime.clampInt(svc.state.strumMaxSpread, 0, kMaxSpreadLabels.length - 1, 3);
            svc.bindParam("strumMaxSpread", function (param) {
                svc.state.strumMaxSpread = SomfRuntime.clampInt(param.value, 0, kMaxSpreadLabels.length - 1, 3);
                svc.persistState(true);
            });

            bindBoolParam("strumAlternate", "strumAlternate", false);
            bindIntParam("strumVelSlope", "strumVelSlope", -100, 100, 0);
            bindIntParam("strumHumanize", "strumHumanize", 0, 100, 0);

            var tolLabels = zh
                ? ["严格对齐 (1/128 拍)", "紧凑聚簇 (1/64 拍)", "标准容差 (1/32 拍 · Cubase 16)", "宽容差 (1/16 拍)"]
                : ["Strict (1/128)", "Tight (1/64)", "Standard (1/32 · Cubase 16)", "Wide (1/16)"];
            store.strumClusterTol = svc.paramList.addList("strumClusterTol");
            for (var t = 0; t < tolLabels.length; t++) store.strumClusterTol.appendString(tolLabels[t]);
            store.strumClusterTol.default = 2;
            store.strumClusterTol.value = SomfRuntime.clampInt(svc.state.strumClusterTol, 0, tolLabels.length - 1, 2);
            svc.bindParam("strumClusterTol", function (param) {
                svc.state.strumClusterTol = SomfRuntime.clampInt(param.value, 0, tolLabels.length - 1, 2);
                svc.persistState(true);
            });

            bindBoolParam("strumNonDestructive", "strumNonDestructive", true);

            // 顶栏面板触发按钮（瞬时动作按钮，点按后立即复归 false）
            function bindActionButton(btnName, commandName) {
                var bp = svc.paramList.addParam(btnName);
                bp.default = false;
                bp.value = false;
                store[btnName] = bp;
                svc.bindParam(btnName, function (param) {
                    var pressed = !!param.value;
                    svc.syncSilent(function () { param.value = false; });
                    if (!pressed) return;
                    if (!guardModEnabled(svc)) return;
                    dispatchMusicCommand(commandName);
                });
            }

            bindActionButton("strumBtnApply", kCmdApply);
            bindActionButton("strumBtnDown", kCmdQuickDown);
            bindActionButton("strumBtnUp", kCmdQuickUp);
            bindActionButton("strumBtnReset", kCmdReset);
            bindActionButton("strumBtnDialog", kCmdDialog);
        },

        onSyncParams: function (svc) {
            var store = svc.modStore.midiStrum;
            if (!store) return;
            if (store.strumNoteStarts) store.strumNoteStarts.value = !!svc.state.strumNoteStarts;
            if (store.strumStartStrength) store.strumStartStrength.value = svc.state.strumStartStrength;
            if (store.strumStartSlope) store.strumStartSlope.value = svc.state.strumStartSlope;
            if (store.strumStartPos) store.strumStartPos.value = svc.state.strumStartPos;
            if (store.strumFixedEnds) store.strumFixedEnds.value = !!svc.state.strumFixedEnds;
            if (store.strumNoteEnds) store.strumNoteEnds.value = !!svc.state.strumNoteEnds;
            if (store.strumEndStrength) store.strumEndStrength.value = svc.state.strumEndStrength;
            if (store.strumEndSlope) store.strumEndSlope.value = svc.state.strumEndSlope;
            if (store.strumMaxSpread) store.strumMaxSpread.value = svc.state.strumMaxSpread;
            if (store.strumAlternate) store.strumAlternate.value = !!svc.state.strumAlternate;
            if (store.strumVelSlope) store.strumVelSlope.value = svc.state.strumVelSlope;
            if (store.strumHumanize) store.strumHumanize.value = svc.state.strumHumanize;
            if (store.strumClusterTol) store.strumClusterTol.value = svc.state.strumClusterTol;
            if (store.strumNonDestructive) store.strumNonDestructive.value = !!svc.state.strumNonDestructive;
        },

        addIns: {
            "midi-strum:note-editor-panel": function () {
                return new MidiStrumAddInComponent();
            }
        },

        taskFactories: {
            "midi-strum:dialog": function (svc) {
                return new MidiStrumDialogTask(svc);
            }
        },

        commands: {
            "midi-strum:apply": function (svc, context) {
                if (!guardModEnabled(svc)) return;
                runStrumApply(context, svc, readConfigFromState(svc));
            },

            "midi-strum:quick-down": function (svc, context) {
                if (!guardModEnabled(svc)) return;
                var base = readConfigFromState(svc);
                var mag = Math.abs(base.startStrength) || 35;
                if (svc && svc.state) {
                    svc.state.strumNoteStarts = true;
                    svc.state.strumStartStrength = mag;
                    svc.persistState(true);
                    svc.syncAllParamsFromState();
                }
                runStrumApply(context, svc, readConfigFromState(svc, {
                    noteStarts: true,
                    startStrength: mag,
                    alternate: false
                }));
            },

            "midi-strum:quick-up": function (svc, context) {
                if (!guardModEnabled(svc)) return;
                var base = readConfigFromState(svc);
                var mag = Math.abs(base.startStrength) || 35;
                if (svc && svc.state) {
                    svc.state.strumNoteStarts = true;
                    svc.state.strumStartStrength = -mag;
                    svc.persistState(true);
                    svc.syncAllParamsFromState();
                }
                runStrumApply(context, svc, readConfigFromState(svc, {
                    noteStarts: true,
                    startStrength: -mag,
                    alternate: false
                }));
            },

            "midi-strum:quick-alternate": function (svc, context) {
                if (!guardModEnabled(svc)) return;
                var base = readConfigFromState(svc);
                var mag = Math.abs(base.startStrength) || 35;
                var signed = (base.startStrength < 0) ? -mag : mag;
                runStrumApply(context, svc, readConfigFromState(svc, {
                    noteStarts: true,
                    startStrength: signed,
                    alternate: true
                }));
            },

            "midi-strum:reset": function (svc, context) {
                if (!guardModEnabled(svc)) return;
                runStrumReset(context, svc);
            },

            "midi-strum:freeze": function (svc, context) {
                if (!guardModEnabled(svc)) return;
                runStrumFreeze(context);
            }
        }
    });
})();
