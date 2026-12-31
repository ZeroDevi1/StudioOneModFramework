(function () {
    // ========================================================================
    // Multi-track Editor Plus — Cubase 风格多轨编辑增强 Mod
    // 1. Cubase 式「仅编辑当前轨 / 允许编辑多轨」一键切换、独编选中音符轨、上下切换可见轨
    //    （基于宿主原生 TrackList.getTrack(i) + MusicEditorModel.multiTrackEditor 的
    //      isVisibleTrack / isEditTrack / editTrack(track, bool) / showTrack(track, bool)）
    // 2. 背景音符透明度 / 降饱和鬼影淡灰 / 隐藏背景力度条（Native Chainable Hook 联动）
    // 3. 跨轨声部选择（选最高声部 / 选最低声部 / 仅选当前活动轨音符）
    // ========================================================================

    var MOD_ID = "multitrack-editor-plus";
    var kClusterTol = 0.0625;

    function setStatus(svc, text) {
        if (!svc) return;
        svc.state.mtStatusText = String(text || "");
        if (svc.modStore && svc.modStore.multitrack && svc.modStore.multitrack.statusParam) {
            svc.syncSilent(function () {
                try {
                    svc.modStore.multitrack.statusParam.value = svc.state.mtStatusText;
                } catch (e) {}
            });
        }
    }

    function opacityLabel(idx, zh) {
        var zhNames = ["宿主默认 (60%)", "极淡 15%", "柔和 30%", "均衡 45%", "清晰 65%", "明亮 85%", "全亮 100%"];
        var enNames = ["Host Default (60%)", "Whisper 15%", "Subtle 30%", "Balanced 45%", "Clear 65%", "Bright 85%", "Full 100%"];
        var i = SomfRuntime.clampInt(idx, 0, 6, 0);
        return zh ? zhNames[i] : enNames[i];
    }

    function colorModeLabel(idx, zh) {
        var zhNames = ["保持轨色", "柔和降饱和", "鬼影淡灰"];
        var enNames = ["Track Color", "Soft Muted", "Ghost Gray"];
        var i = SomfRuntime.clampInt(idx, 0, 2, 0);
        return zh ? zhNames[i] : enNames[i];
    }

    // ------------------------------------------------------------------------
    // 宿主原生 TrackList 与 MultiTrackFocusSelector 访问
    // ------------------------------------------------------------------------
    function findMultiTrackSelector(context) {
        try {
            if (context && context.editor) {
                if (context.editor.model && context.editor.model.multiTrackEditor) {
                    return context.editor.model.multiTrackEditor;
                }
                if (context.editor.multiTrackEditor) {
                    return context.editor.multiTrackEditor;
                }
            }
        } catch (e) {}

        try {
            if (Host && Host.Objects && Host.Objects.getObjectByUrl) {
                var urls = [
                    "studioapp/DocumentManager/ActiveDocument/Editor/MusicEditor",
                    "object://studioapp/DocumentManager/ActiveDocument/Editor/MusicEditor",
                    "studioapp/DocumentManager/ActiveDocument/EditEnvironment/ActiveEditor"
                ];
                for (var i = 0; i < urls.length; i++) {
                    var ed = Host.Objects.getObjectByUrl(urls[i]);
                    if (!ed) continue;
                    if (ed.model && ed.model.multiTrackEditor) return ed.model.multiTrackEditor;
                    if (ed.multiTrackEditor) return ed.multiTrackEditor;
                }
            }
        } catch (e) {}
        return null;
    }

    function isValidTrackList(obj) {
        if (!obj) return false;
        try {
            return (typeof obj.numTracks === "number" && typeof obj.getTrack === "function");
        } catch (e) {
            return false;
        }
    }

    function findMainTrackList(context) {
        try {
            if (context && isValidTrackList(context.mainTrackList)) {
                return context.mainTrackList;
            }
        } catch (e) {}
        try {
            if (context && context.editor) {
                if (isValidTrackList(context.editor.mainTrackList)) return context.editor.mainTrackList;
                if (context.editor.document && isValidTrackList(context.editor.document.mainTrackList)) {
                    return context.editor.document.mainTrackList;
                }
            }
        } catch (e) {}
        try {
            if (Host && Host.Objects && Host.Objects.getObjectByUrl) {
                var urls = [
                    "studioapp/DocumentManager/ActiveDocument/TrackList",
                    "object://studioapp/DocumentManager/ActiveDocument/TrackList"
                ];
                for (var i = 0; i < urls.length; i++) {
                    var tl = Host.Objects.getObjectByUrl(urls[i]);
                    if (isValidTrackList(tl)) return tl;
                    if (tl && isValidTrackList(tl.mainTrackList)) return tl.mainTrackList;
                }
                var doc = Host.Objects.getObjectByUrl("studioapp/DocumentManager/ActiveDocument");
                if (doc && isValidTrackList(doc.mainTrackList)) return doc.mainTrackList;
                if (doc && isValidTrackList(doc.trackList)) return doc.trackList;
            }
        } catch (e) {}
        return null;
    }

    function sameTrack(a, b) {
        if (!a || !b) return false;
        if (a === b) return true;
        try {
            // 宿主原生 Track / MediaTrack 的唯一标识属性为 trackID（字符串）
            if (a.trackID !== undefined && a.trackID !== null && a.trackID !== "" &&
                b.trackID !== undefined && b.trackID !== null && b.trackID !== "" &&
                a.trackID === b.trackID) {
                return true;
            }
        } catch (e0) {}
        try {
            if (a.uid !== undefined && a.uid !== null && a.uid !== "" &&
                b.uid !== undefined && b.uid !== null && b.uid !== "" &&
                a.uid === b.uid) {
                return true;
            }
        } catch (e) {}
        try {
            if (typeof a.trackIndex === "number" && typeof b.trackIndex === "number" &&
                a.trackIndex >= 0 && a.trackIndex === b.trackIndex &&
                a.mediaType === b.mediaType &&
                typeof a.name === "string" && typeof b.name === "string" && a.name === b.name) {
                return true;
            }
        } catch (e1) {}
        try {
            if (typeof a.name === "string" && typeof b.name === "string" && a.name === b.name &&
                a.mediaType === b.mediaType && a.channel && b.channel && a.channel === b.channel) {
                return true;
            }
        } catch (e2) {}
        return false;
    }

    function pushUniqueTrack(list, track) {
        if (!list || !track) return false;
        for (var i = 0; i < list.length; i++) {
            if (sameTrack(list[i], track)) return false;
        }
        list.push(track);
        return true;
    }

    function mergeUniqueTracks(lists) {
        var out = [];
        for (var i = 0; i < lists.length; i++) {
            var arr = lists[i];
            if (!arr) continue;
            for (var j = 0; j < arr.length; j++) {
                pushUniqueTrack(out, arr[j]);
            }
        }
        return out;
    }

    function trackDisplayName(track) {
        if (!track) return "";
        try {
            if (typeof track.name === "string" && track.name.length > 0) return track.name;
        } catch (e) {}
        return "";
    }

    function extractTrackFromRegion(region) {
        if (!region) return [];
        var hops = [];
        try {
            if (typeof region.getTrack === "function") {
                var direct = region.getTrack();
                if (direct) hops.push(direct);
            }
        } catch (e0) {}
        try { if (region.track) hops.push(region.track); } catch (e1) {}
        try { if (region.parent) hops.push(region.parent); } catch (e2) {}
        try { if (region.parentLayer) hops.push(region.parentLayer); } catch (e3) {}
        try {
            if (region.parent && typeof region.parent.getTrack === "function") {
                var pt = region.parent.getTrack();
                if (pt) hops.push(pt);
            }
        } catch (e4) {}
        try { if (region.parent && region.parent.parent) hops.push(region.parent.parent); } catch (e5) {}
        try { if (region.parent && region.parent.track) hops.push(region.parent.track); } catch (e6) {}
        try { if (region.parentLayer && region.parentLayer.parent) hops.push(region.parentLayer.parent); } catch (e7) {}
        try { if (region.parentLayer && region.parentLayer.track) hops.push(region.parentLayer.track); } catch (e8) {}
        return hops;
    }

    function scanTracks(context, mt, extraCandidates) {
        var result = {
            trackList: null,
            musicTracks: [],
            visibleTracks: [],
            editTracks: [],
            bgTracks: []
        };
        var tl = findMainTrackList(context);
        result.trackList = tl;
        if (!mt) return result;

        // 宿主 TrackList.numTracks / getTrack(i) 按扁平 TrackListItem 行遍历：
        // 当某轨展开了自动化包络或分层时，每个子行都会返回同一个所属 Track 对象。
        // 必须按轨道身份严格去重，否则单轨独编态会因 editTracks 重复计数而被误判为多轨态。
        var seen = [];
        function considerTrack(t) {
            if (!t) return;
            if (!pushUniqueTrack(seen, t)) return;

            var isVis = false;
            var isEd = false;
            try { isVis = (typeof mt.isVisibleTrack === "function") ? !!mt.isVisibleTrack(t) : false; } catch (e2) {}
            try { isEd = (typeof mt.isEditTrack === "function") ? !!mt.isEditTrack(t) : false; } catch (e3) {}

            var isMusic = false;
            try { isMusic = (t.mediaType === "Music"); } catch (e4) {}
            if (isMusic) result.musicTracks.push(t);
            if (isVis || isEd) result.visibleTracks.push(t);
            if (isEd) result.editTracks.push(t);
            if (isVis && !isEd) result.bgTracks.push(t);
        }

        if (tl) {
            var total = 0;
            try { total = tl.numTracks; } catch (e) { total = 0; }
            for (var i = 0; i < total; i++) {
                var t = null;
                try { t = tl.getTrack(i); } catch (e1) { continue; }
                considerTrack(t);
            }
        }

        // 兜底补充：若活动轨/已可见轨位于折叠文件夹内，仍可从焦点轨、活动片段与候选列表拾取
        try {
            if (typeof mt.getFocusTrack === "function") {
                considerTrack(mt.getFocusTrack());
            }
        } catch (e5) {}

        if (context && context.activeRegion) {
            var actHops = extractTrackFromRegion(context.activeRegion);
            for (var ah = 0; ah < actHops.length; ah++) {
                var cand = actHops[ah];
                try {
                    if ((typeof mt.isVisibleTrack === "function" && mt.isVisibleTrack(cand)) ||
                        (typeof mt.isEditTrack === "function" && mt.isEditTrack(cand))) {
                        considerTrack(cand);
                        break;
                    }
                } catch (e6) {}
            }
        }

        if (extraCandidates && extraCandidates.length > 0) {
            for (var ex = 0; ex < extraCandidates.length; ex++) {
                var c = extraCandidates[ex];
                if (!c) continue;
                try {
                    if ((typeof mt.isVisibleTrack === "function" && mt.isVisibleTrack(c)) ||
                        (typeof mt.isEditTrack === "function" && mt.isEditTrack(c))) {
                        considerTrack(c);
                    }
                } catch (e7) {}
            }
        }

        return result;
    }

    function matchTrackInPool(candidate, pool, mt) {
        if (!candidate) return null;
        if (pool) {
            for (var i = 0; i < pool.length; i++) {
                if (sameTrack(pool[i], candidate)) return pool[i];
            }
        }
        if (mt) {
            try {
                if ((typeof mt.isVisibleTrack === "function" && mt.isVisibleTrack(candidate)) ||
                    (typeof mt.isEditTrack === "function" && mt.isEditTrack(candidate))) {
                    return candidate;
                }
            } catch (e) {}
        }
        return null;
    }

    function resolveTrackFromRegion(region, mt, pool) {
        if (!region) return null;
        var hops = extractTrackFromRegion(region);
        for (var i = 0; i < hops.length; i++) {
            var matched = matchTrackInPool(hops[i], pool, mt);
            if (matched) return matched;
        }
        return null;
    }

    function resolveSelectedNoteTrack(context, mt, scan) {
        var pool = mergeUniqueTracks([scan.editTracks, scan.visibleTracks, scan.musicTracks]);
        var focusTrack = null;
        try {
            if (mt && typeof mt.getFocusTrack === "function") {
                var rawFocus = mt.getFocusTrack();
                if (rawFocus) focusTrack = matchTrackInPool(rawFocus, pool, mt) || rawFocus;
            }
        } catch (e0) {}

        var firstNote = null;
        var firstSelectedTrack = null;
        try {
            if (context && context.iterator) {
                var it = context.iterator;
                if (typeof it.first === "function") it.first();
                while (!it.done()) {
                    var ev = it.next();
                    if (!ev) continue;
                    if (!firstNote) firstNote = ev;
                    if (ev.selected) {
                        var tSel = resolveTrackFromRegion(ev.region || ev.parent, mt, pool);
                        if (tSel) {
                            // 若跨多轨同时选中了音符，优先锁定当前焦点轨
                            if (focusTrack && sameTrack(tSel, focusTrack)) {
                                return tSel;
                            }
                            if (!firstSelectedTrack) {
                                firstSelectedTrack = tSel;
                            }
                        }
                    }
                }
            }
        } catch (e) {}

        if (firstSelectedTrack) return firstSelectedTrack;
        if (focusTrack) return focusTrack;

        if (context && context.activeRegion) {
            var tAct = resolveTrackFromRegion(context.activeRegion, mt, pool);
            if (tAct) return tAct;
        }
        if (firstNote) {
            var tFirst = resolveTrackFromRegion(firstNote.region || firstNote.parent, mt, pool);
            if (tFirst) return tFirst;
        }
        return scan.editTracks.length > 0 ? scan.editTracks[0] : (scan.visibleTracks.length > 0 ? scan.visibleTracks[0] : null);
    }

    function setTrackEditable(mt, track, editable) {
        if (!mt || !track) return false;
        try {
            if (typeof mt.editTrack === "function") {
                mt.editTrack(track, !!editable);
                return true;
            }
        } catch (e) {
            SomfRuntime.log("[MultiTrackPlus] editTrack failed: " + e);
        }
        return false;
    }

    function ensureTrackVisible(mt, track) {
        if (!mt || !track) return;
        try {
            if (typeof mt.isVisibleTrack === "function" && mt.isVisibleTrack(track)) return;
            if (typeof mt.showTrack === "function") {
                mt.showTrack(track, true);
            }
        } catch (e) {}
    }

    function isolateSingleTrack(mt, target, allVisible) {
        if (!mt || !target) return;
        // 1. 先点亮目标轨并设为焦点
        ensureTrackVisible(mt, target);
        setTrackEditable(mt, target, true);
        try { if (typeof mt.setFocusTrack === "function") mt.setFocusTrack(target); } catch (e) {}

        // 2. 逐一关闭其余可见轨的铅笔编辑态，但显式保持它们可见（作为背景参考，防止误点）
        for (var i = 0; i < allVisible.length; i++) {
            var other = allVisible[i];
            if (sameTrack(other, target)) continue;
            setTrackEditable(mt, other, false);
            ensureTrackVisible(mt, other);
        }
    }

    // Cubase 风格：一键在「仅编辑当前轨（其余轨保持背景可见且防误点）」与「允许编辑全部可见多轨」间切换
    function runToggleEditActiveOnly(svc, context) {
        var zh = SomfRuntime.isZh();
        var mt = findMultiTrackSelector(context);
        if (!mt) {
            setStatus(svc, zh ? "请先打开音符编辑器（钢琴卷帘）" : "Open Note Editor first");
            return;
        }
        var store = (svc && svc.modStore && svc.modStore.multitrack) ? svc.modStore.multitrack : {};
        var savedTracks = store.lastMultiTracks || [];
        var scan = scanTracks(context, mt, savedTracks);
        if (!scan.trackList && scan.visibleTracks.length === 0 && scan.editTracks.length === 0) {
            SomfRuntime.log("[MultiTrackPlus] TrackList not found.");
            setStatus(svc, zh ? "未获取到工程轨道列表" : "TrackList unavailable");
            return;
        }

        var allVisible = mergeUniqueTracks([scan.visibleTracks, scan.editTracks]);

        if (scan.editTracks.length > 1) {
            // 多轨编辑态 -> 切为「仅编辑当前轨」
            store.lastMultiTracks = scan.editTracks.slice();
            var target = resolveSelectedNoteTrack(context, mt, scan);
            if (!target) {
                setStatus(svc, zh ? "未找到目标活动轨" : "No active track found");
                return;
            }
            isolateSingleTrack(mt, target, allVisible);
            var tName = trackDisplayName(target);
            setStatus(svc, zh
                ? ("仅编当前轨: " + (tName || "已锁定") + "（其余轨仅作背景）")
                : ("Active Only: " + (tName || "Locked")));
        } else {
            // 单轨独编态 -> 恢复「允许编辑多轨」
            var toEnable = allVisible.slice();
            if (toEnable.length <= 1 && savedTracks.length > 0) {
                var validSaved = [];
                for (var s = 0; s < savedTracks.length; s++) {
                    var matched = matchTrackInPool(savedTracks[s], scan.musicTracks, mt);
                    if (matched) pushUniqueTrack(validSaved, matched);
                }
                toEnable = mergeUniqueTracks([toEnable, validSaved]);
            }
            if (toEnable.length <= 1) {
                setStatus(svc, zh ? "请先在左侧轨表点亮 2 条以上可见轨" : "Show 2+ tracks in Track List first");
                return;
            }
            var curFocus = null;
            try { if (typeof mt.getFocusTrack === "function") curFocus = mt.getFocusTrack(); } catch (e0) {}
            for (var i = 0; i < toEnable.length; i++) {
                ensureTrackVisible(mt, toEnable[i]);
                setTrackEditable(mt, toEnable[i], true);
            }
            if (curFocus) {
                try { if (typeof mt.setFocusTrack === "function") mt.setFocusTrack(curFocus); } catch (e1) {}
            }
            setStatus(svc, zh
                ? ("允许编辑多轨（共 " + toEnable.length + " 轨可编辑）")
                : ("Multi-track Edit (" + toEnable.length + " tracks)"));
        }
    }

    // 独编选中音符所在轨
    function runIsolateSelectedTrack(svc, context) {
        var zh = SomfRuntime.isZh();
        var mt = findMultiTrackSelector(context);
        if (!mt) {
            setStatus(svc, zh ? "请先打开音符编辑器" : "Open Note Editor first");
            return;
        }
        var store = (svc && svc.modStore && svc.modStore.multitrack) ? svc.modStore.multitrack : {};
        var scan = scanTracks(context, mt, store.lastMultiTracks);
        if (!scan.trackList && scan.visibleTracks.length === 0 && scan.editTracks.length === 0) {
            setStatus(svc, zh ? "未获取到工程轨道列表" : "TrackList unavailable");
            return;
        }
        var target = resolveSelectedNoteTrack(context, mt, scan);
        if (!target) {
            setStatus(svc, zh ? "请先选中目标轨道的音符" : "Select a note first");
            return;
        }
        if (svc && svc.modStore && svc.modStore.multitrack && scan.editTracks.length > 1) {
            svc.modStore.multitrack.lastMultiTracks = scan.editTracks.slice();
        }
        var allVisible = mergeUniqueTracks([scan.visibleTracks, scan.editTracks, [target]]);
        isolateSingleTrack(mt, target, allVisible);
        var tName = trackDisplayName(target);
        setStatus(svc, zh
            ? ("独编选中轨: " + (tName || "已锁定"))
            : ("Isolated: " + (tName || "Locked")));
    }

    // 在全部可见轨间快速上下轮切当前编辑轨（delta = -1 上一轨 / +1 下一轨）
    function runSwitchVisibleTrack(svc, context, delta) {
        var zh = SomfRuntime.isZh();
        var mt = findMultiTrackSelector(context);
        if (!mt) {
            setStatus(svc, zh ? "请先打开音符编辑器" : "Open Note Editor first");
            return;
        }
        var store = (svc && svc.modStore && svc.modStore.multitrack) ? svc.modStore.multitrack : {};
        var scan = scanTracks(context, mt, store.lastMultiTracks);
        var allVisible = mergeUniqueTracks([scan.visibleTracks, scan.editTracks]);
        if (allVisible.length <= 1) {
            setStatus(svc, zh ? "仅 1 条可见轨，请在轨表勾选更多轨道" : "Need 2+ visible tracks");
            return;
        }

        var curFocus = null;
        try { if (typeof mt.getFocusTrack === "function") curFocus = mt.getFocusTrack(); } catch (e) {}
        if (!curFocus && scan.editTracks.length > 0) {
            curFocus = scan.editTracks[0];
        }
        var curIdx = -1;
        for (var i = 0; i < allVisible.length; i++) {
            if (sameTrack(allVisible[i], curFocus)) {
                curIdx = i;
                break;
            }
        }

        var step = (delta < 0) ? -1 : 1;
        var count = allVisible.length;
        var targetIdx = (curIdx >= 0)
            ? ((curIdx + step) % count + count) % count
            : (step < 0 ? (count - 1) : 0);
        var targetTrack = allVisible[targetIdx];

        if (scan.editTracks.length <= 1) {
            isolateSingleTrack(mt, targetTrack, allVisible);
        } else {
            ensureTrackVisible(mt, targetTrack);
            setTrackEditable(mt, targetTrack, true);
            try { if (typeof mt.setFocusTrack === "function") mt.setFocusTrack(targetTrack); } catch (e2) {}
        }

        var tName = trackDisplayName(targetTrack);
        setStatus(svc, zh
            ? ("当前轨: " + (tName || ("#" + (targetIdx + 1))))
            : ("Active: " + (tName || ("#" + (targetIdx + 1)))));
    }

    function runSwitchNextVisibleTrack(svc, context) {
        runSwitchVisibleTrack(svc, context, 1);
    }

    function runSwitchPrevVisibleTrack(svc, context) {
        runSwitchVisibleTrack(svc, context, -1);
    }

    // ------------------------------------------------------------------------
    // 跨轨声部选择引擎
    // ------------------------------------------------------------------------
    function collectNotesForSelection(context) {
        if (!context || !context.iterator) return [];
        var it = context.iterator;
        var list = [];
        try {
            if (typeof it.first === "function") it.first();
            while (!it.done()) {
                var ev = it.next();
                if (!ev) continue;
                var st = 0;
                try { st = (typeof ev.start === "number") ? ev.start : (ev.startTime ? ev.startTime.musical : 0); } catch (e1) {}
                var reg = null;
                try { if (ev.region) reg = ev.region; } catch (e2) {}
                list.push({
                    event: ev,
                    pitch: Math.round(ev.pitch),
                    start: st,
                    region: reg
                });
            }
        } catch (e) {
            SomfRuntime.log("[MultiTrackPlus] collectNotes failed: " + e);
        }
        list.sort(function (a, b) {
            if (Math.abs(a.start - b.start) > 1e-6) return a.start - b.start;
            return a.pitch - b.pitch;
        });
        return list;
    }

    function applyNativeSelection(context, eventsToSelect) {
        if (!context || !context.editor || !context.functions) return false;
        try {
            var selectFunctions = context.editor.createSelectFunctions(context.functions);
            if (!selectFunctions) return false;
            var wasJournal = (typeof selectFunctions.isJournalEnabled === "function") ? selectFunctions.isJournalEnabled() : false;
            if (typeof selectFunctions.setJournalEnabled === "function") {
                selectFunctions.setJournalEnabled(false);
            }
            try {
                if (!eventsToSelect || eventsToSelect.length === 0) {
                    if (context.editor.selection && typeof context.editor.selection.unselectAll === "function") {
                        context.editor.selection.unselectAll();
                    }
                } else {
                    selectFunctions.selectMultiple(eventsToSelect);
                }
            } finally {
                if (typeof selectFunctions.setJournalEnabled === "function") {
                    selectFunctions.setJournalEnabled(wasJournal);
                }
            }
            if (context.editor.model && typeof context.editor.model.synchronizeEnvelopeSelection === "function") {
                context.editor.model.synchronizeEnvelopeSelection();
            }
            return true;
        } catch (e) {
            SomfRuntime.log("[MultiTrackPlus] applyNativeSelection failed: " + e);
            return false;
        }
    }

    function pickExtremeVoiceEvents(notes, pickLowest, tol) {
        if (!notes || notes.length === 0) return [];
        var t = (typeof tol === "number" && tol >= 0) ? tol : kClusterTol;
        var selected = [];
        var group = [notes[0]];
        var anchor = notes[0].start;

        function flushGroup(g) {
            if (g.length === 0) return;
            var targetPitch = g[0].pitch;
            for (var i = 1; i < g.length; i++) {
                if (pickLowest) {
                    if (g[i].pitch < targetPitch) targetPitch = g[i].pitch;
                } else {
                    if (g[i].pitch > targetPitch) targetPitch = g[i].pitch;
                }
            }
            for (var j = 0; j < g.length; j++) {
                if (g[j].pitch === targetPitch) {
                    selected.push(g[j].event);
                }
            }
        }

        for (var k = 1; k < notes.length; k++) {
            if (notes[k].start - anchor <= t + 1e-6) {
                group.push(notes[k]);
            } else {
                flushGroup(group);
                group = [notes[k]];
                anchor = notes[k].start;
            }
        }
        flushGroup(group);
        return selected;
    }

    function filterActiveRegionEvents(notes, activeRegion) {
        if (!notes || notes.length === 0 || !activeRegion) return [];
        var out = [];
        for (var i = 0; i < notes.length; i++) {
            var n = notes[i];
            if (n.region === activeRegion) {
                out.push(n.event);
            }
        }
        return out;
    }

    function guardEnabled(svc) {
        if (!SomfRuntime.isModEnabled(MOD_ID)) {
            setStatus(svc, SomfRuntime.isZh() ? "多轨编辑增强已在设置中关闭" : "Multi-track Plus is disabled");
            return false;
        }
        return true;
    }

    SomfRuntime.multiTrackEngine = {
        pickExtremeVoiceEvents: pickExtremeVoiceEvents,
        filterActiveRegionEvents: filterActiveRegionEvents,
        runToggleEditActiveOnly: runToggleEditActiveOnly,
        runIsolateSelectedTrack: runIsolateSelectedTrack,
        runSwitchPrevVisibleTrack: runSwitchPrevVisibleTrack,
        runSwitchNextVisibleTrack: runSwitchNextVisibleTrack
    };

    SomfRuntime.registerMod({
        id: MOD_ID,
        name: "Multi-track Editor Plus",
        localizedNameZh: "多轨编辑增强",
        defaultState: {
            mtBgOpacity: 0,
            mtBgColorMode: 0,
            mtHideBgVel: false,
            mtStatusText: ""
        },

        onLoadState: function (kv, svc) {
            if (kv.mt_bg_opacity !== undefined) {
                svc.state.mtBgOpacity = SomfRuntime.clampInt(kv.mt_bg_opacity, 0, 6, 0);
            }
            if (kv.mt_bg_color_mode !== undefined) {
                svc.state.mtBgColorMode = SomfRuntime.clampInt(kv.mt_bg_color_mode, 0, 2, 0);
            }
            if (kv.mt_hide_bg_vel !== undefined) {
                svc.state.mtHideBgVel = SomfRuntime.parseBool(kv.mt_hide_bg_vel, false);
            }
        },

        onSerializeState: function (svc) {
            return {
                mt_bg_opacity: svc.state.mtBgOpacity,
                mt_bg_color_mode: svc.state.mtBgColorMode,
                mt_hide_bg_vel: svc.state.mtHideBgVel ? 1 : 0
            };
        },

        onInit: function (svc) {
            var zh = SomfRuntime.isZh();
            var store = { lastMultiTracks: [] };
            svc.modStore.multitrack = store;

            store.opacityParam = svc.paramList.addList("mtBgOpacity");
            for (var i = 0; i <= 6; i++) {
                store.opacityParam.appendString(opacityLabel(i, zh));
            }
            store.opacityParam.default = 0;
            store.opacityParam.value = svc.state.mtBgOpacity;
            svc.bindParam("mtBgOpacity", function (param) {
                svc.state.mtBgOpacity = SomfRuntime.clampInt(param.value, 0, 6, 0);
                svc.persistState(true);
                setStatus(svc, (zh ? "背景透明: " : "Bg Alpha: ") + opacityLabel(svc.state.mtBgOpacity, zh));
            });

            store.colorModeParam = svc.paramList.addList("mtBgColorMode");
            for (var c = 0; c <= 2; c++) {
                store.colorModeParam.appendString(colorModeLabel(c, zh));
            }
            store.colorModeParam.default = 0;
            store.colorModeParam.value = svc.state.mtBgColorMode;
            svc.bindParam("mtBgColorMode", function (param) {
                svc.state.mtBgColorMode = SomfRuntime.clampInt(param.value, 0, 2, 0);
                svc.persistState(true);
                setStatus(svc, (zh ? "背景色彩: " : "Bg Tint: ") + colorModeLabel(svc.state.mtBgColorMode, zh));
            });

            store.hideVelParam = svc.paramList.addParam("mtHideBgVel");
            store.hideVelParam.default = false;
            store.hideVelParam.value = !!svc.state.mtHideBgVel;
            svc.bindParam("mtHideBgVel", function (param) {
                svc.state.mtHideBgVel = !!param.value;
                svc.persistState(true);
            });

            store.statusParam = svc.paramList.addString("mtStatusText");
            store.statusParam.value = zh ? "多轨/独编切换就绪" : "Multi-track toggle ready";
        },

        onSyncParams: function (svc) {
            var store = svc.modStore.multitrack;
            if (!store) return;
            if (store.opacityParam) store.opacityParam.value = svc.state.mtBgOpacity;
            if (store.colorModeParam) store.colorModeParam.value = svc.state.mtBgColorMode;
            if (store.hideVelParam) store.hideVelParam.value = !!svc.state.mtHideBgVel;
        },

        commands: {
            "multitrack-plus:toggle-edit-active-only": function (svc, context) {
                if (!guardEnabled(svc)) return;
                runToggleEditActiveOnly(svc, context);
            },

            "multitrack-plus:isolate-selected-track": function (svc, context) {
                if (!guardEnabled(svc)) return;
                runIsolateSelectedTrack(svc, context);
            },

            "multitrack-plus:prev-visible-track": function (svc, context) {
                if (!guardEnabled(svc)) return;
                runSwitchPrevVisibleTrack(svc, context);
            },

            "multitrack-plus:next-visible-track": function (svc, context) {
                if (!guardEnabled(svc)) return;
                runSwitchNextVisibleTrack(svc, context);
            },

            "multitrack-plus:cycle-opacity": function (svc) {
                if (!guardEnabled(svc)) return;
                var zh = SomfRuntime.isZh();
                svc.state.mtBgOpacity = (SomfRuntime.clampInt(svc.state.mtBgOpacity, 0, 6, 0) + 1) % 7;
                svc.persistState(true);
                svc.syncAllParamsFromState();
                setStatus(svc, (zh ? "背景透明: " : "Bg Alpha: ") + opacityLabel(svc.state.mtBgOpacity, zh));
            },

            "multitrack-plus:toggle-ghost": function (svc) {
                if (!guardEnabled(svc)) return;
                var zh = SomfRuntime.isZh();
                svc.state.mtBgColorMode = (SomfRuntime.clampInt(svc.state.mtBgColorMode, 0, 2, 0) + 1) % 3;
                svc.persistState(true);
                svc.syncAllParamsFromState();
                setStatus(svc, (zh ? "背景色彩: " : "Bg Tint: ") + colorModeLabel(svc.state.mtBgColorMode, zh));
            },

            "multitrack-plus:select-top-voice": function (svc, context) {
                if (!guardEnabled(svc)) return;
                var zh = SomfRuntime.isZh();
                var notes = collectNotesForSelection(context);
                var picked = pickExtremeVoiceEvents(notes, false, kClusterTol);
                if (applyNativeSelection(context, picked)) {
                    setStatus(svc, zh ? ("已选最高声部 " + picked.length + " 音") : ("Selected " + picked.length + " top notes"));
                }
            },

            "multitrack-plus:select-bass-voice": function (svc, context) {
                if (!guardEnabled(svc)) return;
                var zh = SomfRuntime.isZh();
                var notes = collectNotesForSelection(context);
                var picked = pickExtremeVoiceEvents(notes, true, kClusterTol);
                if (applyNativeSelection(context, picked)) {
                    setStatus(svc, zh ? ("已选最低声部 " + picked.length + " 音") : ("Selected " + picked.length + " bass notes"));
                }
            },

            "multitrack-plus:select-active-only": function (svc, context) {
                if (!guardEnabled(svc)) return;
                var zh = SomfRuntime.isZh();
                var notes = collectNotesForSelection(context);
                var activeReg = context && context.activeRegion;
                var picked = filterActiveRegionEvents(notes, activeReg);
                if (picked.length === 0 && notes.length > 0 && !notes[0].region) {
                    setStatus(svc, zh ? "当前仅单轨或宿主未暴露归属" : "Single part active");
                    return;
                }
                if (applyNativeSelection(context, picked)) {
                    setStatus(svc, zh ? ("仅保留活动轨 " + picked.length + " 音") : ("Active track: " + picked.length + " notes"));
                }
            }
        }
    });
})();
