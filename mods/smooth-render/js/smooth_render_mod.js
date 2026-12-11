(function () {
    var MOD_ID = "smooth-render";

    function fpsModeLabel(mode, zh) {
        var zhNames = [
            "关闭（宿主原生）",
            "60Hz 消除混叠",
            "120Hz 高刷平滑",
            "144Hz+ 超高刷",
            "无上限即时刷新"
        ];
        var enNames = [
            "Off (Host Native)",
            "60Hz De-Aliased",
            "120Hz Smooth",
            "144Hz+ High Refresh",
            "Uncapped Immediate"
        ];
        var i = SomfRuntime.clampInt(mode, 0, 4, 2);
        return zh ? zhNames[i] : enNames[i];
    }

    SomfRuntime.registerMod({
        id: MOD_ID,
        name: "Smooth Render (Experimental)",
        localizedNameZh: "平滑渲染优化（实验）",
        defaultState: {
            smoothRenderFpsMode: 2,
            smoothDragBoost: true,
            smoothFlipModel: false
        },

        onLoadState: function (kv, svc) {
            if (kv.smooth_render_fps_mode !== undefined) {
                svc.state.smoothRenderFpsMode = SomfRuntime.clampInt(kv.smooth_render_fps_mode, 0, 4, 2);
            }
            if (kv.smooth_drag_boost !== undefined) {
                svc.state.smoothDragBoost = SomfRuntime.parseBool(kv.smooth_drag_boost, true);
            }
            if (kv.smooth_flip_model !== undefined) {
                svc.state.smoothFlipModel = SomfRuntime.parseBool(kv.smooth_flip_model, false);
            }
        },

        onSerializeState: function (svc) {
            return {
                smooth_render_fps_mode: SomfRuntime.clampInt(svc.state.smoothRenderFpsMode, 0, 4, 2),
                smooth_drag_boost: svc.state.smoothDragBoost ? 1 : 0,
                smooth_flip_model: svc.state.smoothFlipModel ? 1 : 0
            };
        },

        onInit: function (svc) {
            var zh = SomfRuntime.isZh();
            var store = {};
            svc.modStore.smoothRender = store;

            store.fpsModeParam = svc.paramList.addList("smoothRenderFpsMode");
            for (var i = 0; i <= 4; i++) {
                store.fpsModeParam.appendString(fpsModeLabel(i, zh));
            }
            store.fpsModeParam.default = 2;
            store.fpsModeParam.value = SomfRuntime.clampInt(svc.state.smoothRenderFpsMode, 0, 4, 2);
            svc.bindParam("smoothRenderFpsMode", function (param) {
                svc.state.smoothRenderFpsMode = SomfRuntime.clampInt(param.value, 0, 4, 2);
                svc.persistState(true);
                SomfRuntime.log((zh ? "平滑渲染帧率档位: " : "Smooth Render Target: ") +
                    fpsModeLabel(svc.state.smoothRenderFpsMode, zh));
            });

            store.dragBoostParam = svc.paramList.addParam("smoothDragBoost");
            store.dragBoostParam.default = true;
            store.dragBoostParam.value = !!svc.state.smoothDragBoost;
            svc.bindParam("smoothDragBoost", function (param) {
                svc.state.smoothDragBoost = !!param.value;
                svc.persistState(true);
            });

            store.flipModelParam = svc.paramList.addParam("smoothFlipModel");
            store.flipModelParam.default = false;
            store.flipModelParam.value = !!svc.state.smoothFlipModel;
            svc.bindParam("smoothFlipModel", function (param) {
                svc.state.smoothFlipModel = !!param.value;
                svc.persistState(true);
                SomfRuntime.log(zh
                    ? ("Direct2D Flip Model（实验）: " + (svc.state.smoothFlipModel ? "已开启（重启主窗口完整生效）" : "已关闭（重启恢复）"))
                    : ("Direct2D Flip Model (Exp): " + (svc.state.smoothFlipModel ? "ON (restart for full main-window effect)" : "OFF (restart to restore)")));
            });
        },

        onSyncParams: function (svc) {
            var store = svc.modStore.smoothRender;
            if (!store) return;
            if (store.fpsModeParam) {
                store.fpsModeParam.value = SomfRuntime.clampInt(svc.state.smoothRenderFpsMode, 0, 4, 2);
            }
            if (store.dragBoostParam) {
                store.dragBoostParam.value = !!svc.state.smoothDragBoost;
            }
            if (store.flipModelParam) {
                store.flipModelParam.value = !!svc.state.smoothFlipModel;
            }
        },

        commands: {
            "smooth-render:cycle-fps": function (svc) {
                if (!svc || !SomfRuntime.isModEnabled(MOD_ID)) return;
                var zh = SomfRuntime.isZh();
                svc.state.smoothRenderFpsMode = (SomfRuntime.clampInt(svc.state.smoothRenderFpsMode, 0, 4, 2) + 1) % 5;
                svc.persistState(true);
                svc.syncAllParamsFromState();
                SomfRuntime.log((zh ? "平滑渲染帧率档位: " : "Smooth Render Target: ") +
                    fpsModeLabel(svc.state.smoothRenderFpsMode, zh));
            }
        }
    });
})();
