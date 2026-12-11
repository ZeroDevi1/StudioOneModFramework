(function () {
    var MOD_ID = "smooth-render";

    function normalizeMode(mode) {
        var m = SomfRuntime.clampInt(mode, 0, 4, 3);
        return m === 4 ? 2 : m;
    }

    function fpsModeLabel(mode, zh) {
        var zhNames = [
            "关闭（宿主原生）",
            "60Hz 同步（低负载）",
            "显示器原生同步（1:1 满刷）",
            "显示器半刷同步（1:2 推荐）"
        ];
        var enNames = [
            "Off (Host Native)",
            "60Hz VBlank-Aligned",
            "Native Display VSync (1:1)",
            "Half Display VSync (1:2, Recommended)"
        ];
        var i = normalizeMode(mode);
        return zh ? zhNames[i] : enNames[i];
    }

    SomfRuntime.registerMod({
        id: MOD_ID,
        name: "Smooth Render (VBlank Paced)",
        localizedNameZh: "平滑渲染优化（VBlank 同步）",
        defaultState: {
            smoothRenderFpsMode: 3,
            smoothDragBoost: true
        },

        onLoadState: function (kv, svc) {
            if (kv.smooth_render_fps_mode !== undefined) {
                svc.state.smoothRenderFpsMode = normalizeMode(kv.smooth_render_fps_mode);
            }
            if (kv.smooth_drag_boost !== undefined) {
                svc.state.smoothDragBoost = SomfRuntime.parseBool(kv.smooth_drag_boost, true);
            }
        },

        onSerializeState: function (svc) {
            return {
                smooth_render_fps_mode: normalizeMode(svc.state.smoothRenderFpsMode),
                smooth_drag_boost: svc.state.smoothDragBoost ? 1 : 0
            };
        },

        onInit: function (svc) {
            var zh = SomfRuntime.isZh();
            var store = {};
            svc.modStore.smoothRender = store;

            store.fpsModeParam = svc.paramList.addList("smoothRenderFpsMode");
            for (var i = 0; i <= 3; i++) {
                store.fpsModeParam.appendString(fpsModeLabel(i, zh));
            }
            store.fpsModeParam.default = 3;
            store.fpsModeParam.value = normalizeMode(svc.state.smoothRenderFpsMode);
            svc.bindParam("smoothRenderFpsMode", function (param) {
                svc.state.smoothRenderFpsMode = normalizeMode(param.value);
                svc.persistState(true);
                SomfRuntime.log((zh ? "平滑渲染帧步调: " : "Smooth Render VSync: ") +
                    fpsModeLabel(svc.state.smoothRenderFpsMode, zh));
            });

            store.dragBoostParam = svc.paramList.addParam("smoothDragBoost");
            store.dragBoostParam.default = true;
            store.dragBoostParam.value = !!svc.state.smoothDragBoost;
            svc.bindParam("smoothDragBoost", function (param) {
                svc.state.smoothDragBoost = !!param.value;
                svc.persistState(true);
            });
        },

        onSyncParams: function (svc) {
            var store = svc.modStore.smoothRender;
            if (!store) return;
            if (store.fpsModeParam) {
                store.fpsModeParam.value = normalizeMode(svc.state.smoothRenderFpsMode);
            }
            if (store.dragBoostParam) {
                store.dragBoostParam.value = !!svc.state.smoothDragBoost;
            }
        },

        commands: {
            "smooth-render:cycle-fps": function (svc) {
                if (!svc || !SomfRuntime.isModEnabled(MOD_ID)) return;
                var zh = SomfRuntime.isZh();
                svc.state.smoothRenderFpsMode = (normalizeMode(svc.state.smoothRenderFpsMode) + 1) % 4;
                svc.persistState(true);
                svc.syncAllParamsFromState();
                SomfRuntime.log((zh ? "平滑渲染帧步调: " : "Smooth Render VSync: ") +
                    fpsModeLabel(svc.state.smoothRenderFpsMode, zh));
            }
        }
    });
})();
