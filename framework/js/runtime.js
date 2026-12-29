include_file("resource://{main}/sdk/cclapp.js");

// ============================================================================
// Studio One Mod Framework — JavaScript Mod Runtime
// 新增 Mod 仅需在 mods/<id>/js/ 下调用 SomfRuntime.registerMod({...})
// ============================================================================

var SOMF_PACKAGE_ID = "studioonemodframework.core";
var SOMF_RETAINED_THEME_ID = SOMF_PACKAGE_ID + ".retained";
var SOMF_OBJECT_NAME = "StudioOneModFramework";
var SOMF_STATE_FILE_URL = "local://$APPSETTINGS/StudioOneModFramework.state";
var SOMF_LEGACY_STATE_FILE_URL = "local://$APPSETTINGS/FenderScaleAssistant.state";
var SOMF_HOST_SETTINGS_URL = "local://$APPSETTINGS/Studio Pro.settings";
var SOMF_STATE_SCHEMA = 7;

var SomfRuntime = (function () {
    var registeredMods = [];
    var modManifests = [];
    var eventBus = {};
    var commandRegistry = {};
    var taskFactoryRegistry = {};
    var addInRegistry = {};
    var serviceInstance = null;
    var isChineseUI = false;

    function normalizeModKey(modId) {
        return String(modId || "").replace(/-/g, "_");
    }

    function modStateKey(modId) {
        return "mod_" + normalizeModKey(modId) + "_enabled";
    }

    function modParamName(modId) {
        return "modEnabled_" + normalizeModKey(modId);
    }

    function log(message) {
        try {
            if (Host && Host.Console) {
                Host.Console.writeLine("[SOMF] " + message);
            }
        } catch (e) {}
    }

    function hasCjk(text) {
        return typeof text === "string" && /[\u4e00-\u9fff]/.test(text);
    }

    function detectChineseUI() {
        try {
            if (Host && Host.Settings && Host.Settings.getAttributes) {
                var groups = ["Application", "General", "Localization"];
                for (var i = 0; i < groups.length; i++) {
                    var attrs = Host.Settings.getAttributes(groups[i]);
                    if (!attrs || !attrs.getAttribute) continue;
                    var lang = attrs.getAttribute("language") || attrs.getAttribute("Language") || attrs.getAttribute("locale");
                    if (lang) {
                        var lower = String(lang).toLowerCase();
                        if (lower.indexOf("zh") >= 0 || lower.indexOf("chinese") >= 0) return true;
                        if (lower.indexOf("en") === 0 || lower.indexOf("english") >= 0) return false;
                    }
                }
            }
        } catch (e) {}

        try {
            if (typeof JSTRANSLATE === "function") {
                if (hasCjk(JSTRANSLATE("Reset")) || hasCjk(JSTRANSLATE("Close")) || hasCjk(JSTRANSLATE("Cancel"))) {
                    return true;
                }
            }
        } catch (e) {}

        try {
            var url = Host.Url(SOMF_HOST_SETTINGS_URL);
            if (Host.IO.File(url).exists()) {
                var reader = Host.IO.openTextFile(url);
                if (reader) {
                    try {
                        var foundZhHint = false;
                        while (!reader.endOfStream) {
                            var line = reader.readLine();
                            if (!line) continue;
                            var m = line.match(/language="([^"]+)"/i);
                            if (m && m[1]) {
                                var lv = m[1].toLowerCase();
                                return lv.indexOf("zh") >= 0 || lv.indexOf("chinese") >= 0;
                            }
                            if (line.indexOf("languageRevision-zh=") >= 0 || line.indexOf("accepted-zh=") >= 0) {
                                foundZhHint = true;
                            }
                        }
                        if (foundZhHint) return true;
                    } finally {
                        reader.close();
                    }
                }
            }
        } catch (e) {}

        return false;
    }

    function clampInt(val, minVal, maxVal, fallback) {
        var n = parseInt(val, 10);
        if (isNaN(n) || n < minVal || n > maxVal) return fallback;
        return n;
    }

    function clampFloat(val, minVal, maxVal, fallback) {
        var n = parseFloat(val);
        if (isNaN(n) || n < minVal || n > maxVal) return fallback;
        return n;
    }

    function parseBool(v, fallback) {
        if (v === "1" || v === "true" || v === true || v === 1) return true;
        if (v === "0" || v === "false" || v === false || v === 0) return false;
        return fallback;
    }

    function ensureOverlayThemeLoaded() {
        try {
            var themes = Host.GUI && Host.GUI.Themes;
            if (!themes) return;
            if (!themes.getTheme(SOMF_RETAINED_THEME_ID)) {
                themes.loadTheme(Host.Url("package://" + SOMF_PACKAGE_ID + "/skin/", true), SOMF_RETAINED_THEME_ID);
            }
        } catch (e) {
            log("loadTheme failed: " + e);
        }
    }

    function on(eventName, handler) {
        if (!eventName || typeof handler !== "function") return;
        if (!eventBus[eventName]) eventBus[eventName] = [];
        eventBus[eventName].push(handler);
    }

    function emit(eventName, payload) {
        var list = eventBus[eventName];
        if (!list) return;
        for (var i = 0; i < list.length; i++) {
            try {
                list[i](payload, serviceInstance);
            } catch (e) {
                log("event '" + eventName + "' error: " + e);
            }
        }
    }

    function registerModManifests(manifests) {
        if (!manifests || !manifests.length) return;
        for (var i = 0; i < manifests.length; i++) {
            var item = manifests[i];
            if (item && item.id) {
                modManifests.push(item);
            }
        }
    }

    function isModEnabled(modId) {
        var svc = getLiveService();
        if (!svc || !svc.state) return true;
        if (!svc.state.somfMasterEnabled) return false;
        if (modId && svc.state.modEnabled && svc.state.modEnabled[modId] === false) {
            return false;
        }
        return true;
    }

    function registerMod(modDef) {
        if (!modDef || !modDef.id) return;
        registeredMods.push(modDef);
        if (modDef.commands) {
            for (var key in modDef.commands) {
                if (modDef.commands.hasOwnProperty(key)) {
                    commandRegistry[key] = modDef.commands[key];
                }
            }
        }
        if (modDef.taskFactories) {
            for (var tKey in modDef.taskFactories) {
                if (modDef.taskFactories.hasOwnProperty(tKey)) {
                    taskFactoryRegistry[tKey] = modDef.taskFactories[tKey];
                }
            }
        }
        if (modDef.addIns) {
            for (var aKey in modDef.addIns) {
                if (modDef.addIns.hasOwnProperty(aKey)) {
                    addInRegistry[aKey] = modDef.addIns[aKey];
                }
            }
        }
    }

    commandRegistry["somf:toggle-master"] = function (svc) {
        if (!svc) return;
        svc.state.somfMasterEnabled = !svc.state.somfMasterEnabled;
        svc.persistState(true);
        svc.syncAllParamsFromState();
        log((isChineseUI ? "Mod 框架总开关: " : "Mod Framework Master: ") +
            (svc.state.somfMasterEnabled ? (isChineseUI ? "已启用" : "ENABLED") : (isChineseUI ? "已全部卸载 Hook" : "UNLOADED (0 hooks)")));
    };

    function getLiveService() {
        if (serviceInstance) return serviceInstance;
        try {
            if (Host && Host.Objects) {
                return Host.Objects.getObjectByUrl(SOMF_OBJECT_NAME);
            }
        } catch (e) {}
        return null;
    }

    function isZh() {
        return isChineseUI;
    }

    function createService() {
        return new SomfFrameworkService();
    }

    function createEditTask(commandKey) {
        var customFactory = taskFactoryRegistry[commandKey];
        if (typeof customFactory === "function") {
            ensureOverlayThemeLoaded();
            try {
                var task = customFactory(getLiveService());
                if (task) return task;
            } catch (e) {
                log("taskFactory '" + commandKey + "' failed: " + e);
            }
        }
        return {
            interfaces: [Host.Interfaces.IEditTask],
            prepareEdit: function () {
                return Host.Results.kResultOk;
            },
            performEdit: function (context) {
                try {
                    ensureOverlayThemeLoaded();
                    var handler = commandRegistry[commandKey];
                    if (typeof handler === "function") {
                        handler(getLiveService(), context);
                    }
                } catch (e) {
                    log("command '" + commandKey + "' failed: " + e);
                }
                return Host.Results.kResultOk;
            }
        };
    }

    function createAddIn(addInKey, args) {
        ensureOverlayThemeLoaded();
        var factory = addInRegistry[addInKey];
        if (typeof factory === "function") {
            try {
                var inst = factory(getLiveService(), args);
                if (inst) return inst;
            } catch (e) {
                log("addIn '" + addInKey + "' failed: " + e);
            }
        }
        return new CCL.JS.Component();
    }

    function SomfFrameworkService() {
        this.isSyncingParams = false;
        this.langZhParam = null;
        this.masterEnabledParam = null;
        this.modEnabledParams = {};
        this.state = {
            schema: SOMF_STATE_SCHEMA,
            seq: 0,
            somfMasterEnabled: true,
            modEnabled: {}
        };
        this.rawState = {};
        this.paramHandlers = {};
        this.modStore = {};
        this.stateUrl = null;
        this.legacyStateUrl = null;
    }

    SomfFrameworkService.prototype = new CCL.JS.Component();

    SomfFrameworkService.prototype.initialize = function (context) {
        CCL.JS.Component.prototype.initialize.call(this, context);

        isChineseUI = detectChineseUI();
        this.stateUrl = Host.Url(SOMF_STATE_FILE_URL);
        this.legacyStateUrl = Host.Url(SOMF_LEGACY_STATE_FILE_URL);

        // 1. 收集所有已注册 Mod 的默认状态及独立启停默认态
        for (var mIdx = 0; mIdx < modManifests.length; mIdx++) {
            this.state.modEnabled[modManifests[mIdx].id] = true;
        }
        for (var i = 0; i < registeredMods.length; i++) {
            var m = registeredMods[i];
            if (this.state.modEnabled[m.id] === undefined) {
                this.state.modEnabled[m.id] = true;
            }
            if (m.defaultState) {
                for (var k in m.defaultState) {
                    if (m.defaultState.hasOwnProperty(k)) {
                        this.state[k] = m.defaultState[k];
                    }
                }
            }
        }

        // 2. 加载持久化配置（首次自动从 FenderScaleAssistant.state 迁移）
        var migrated = this.loadStateFile();

        // 3. 注册框架公共参数（含总开关与各 Mod 独立开关/卸载参数）并初始化所有 Mod 的参数
        var self = this;
        this.isSyncingParams = true;
        try {
            this.langZhParam = this.paramList.addParam("langZh");
            this.langZhParam.default = isChineseUI;
            this.langZhParam.value = isChineseUI;

            this.masterEnabledParam = this.paramList.addParam("somfMasterEnabled");
            this.masterEnabledParam.default = true;
            this.masterEnabledParam.value = !!this.state.somfMasterEnabled;
            this.bindParam("somfMasterEnabled", function (param) {
                self.state.somfMasterEnabled = !!param.value;
                self.persistState(true);
                emit("framework:master-changed", { enabled: self.state.somfMasterEnabled });
                log((isChineseUI ? "Mod 框架总开关: " : "Mod Framework Master: ") +
                    (self.state.somfMasterEnabled ? "ON" : "OFF (hooks unloaded)"));
            });

            var modIdsForParams = [];
            var seenModId = {};
            for (var mf = 0; mf < modManifests.length; mf++) {
                if (!seenModId[modManifests[mf].id]) {
                    seenModId[modManifests[mf].id] = true;
                    modIdsForParams.push(modManifests[mf].id);
                }
            }
            for (var rm = 0; rm < registeredMods.length; rm++) {
                if (!seenModId[registeredMods[rm].id]) {
                    seenModId[registeredMods[rm].id] = true;
                    modIdsForParams.push(registeredMods[rm].id);
                }
            }

            for (var mp = 0; mp < modIdsForParams.length; mp++) {
                (function (targetModId) {
                    var pName = modParamName(targetModId);
                    var p = self.paramList.addParam(pName);
                    p.default = true;
                    p.value = (self.state.modEnabled[targetModId] !== false);
                    self.modEnabledParams[targetModId] = p;
                    self.bindParam(pName, function (param) {
                        var nextVal = !!param.value;
                        self.state.modEnabled[targetModId] = nextVal;
                        self.persistState(true);
                        emit("framework:mod-enabled-changed", { modId: targetModId, enabled: nextVal });
                        log((isChineseUI ? "Mod [" : "Mod [") + targetModId + "]: " + (nextVal ? "ENABLED" : "UNLOADED"));
                    });
                })(modIdsForParams[mp]);
            }

            for (var j = 0; j < registeredMods.length; j++) {
                var mod = registeredMods[j];
                try {
                    if (typeof mod.onInit === "function") {
                        mod.onInit(this);
                    }
                } catch (e) {
                    log("mod '" + mod.id + "' onInit failed: " + e);
                }
            }
        } finally {
            this.isSyncingParams = false;
        }

        // 4. 所有参数就绪后触发各 Mod 的 postInit（如刷新初始槽位）
        for (var p = 0; p < registeredMods.length; p++) {
            var postMod = registeredMods[p];
            if (typeof postMod.onPostInit === "function") {
                try {
                    postMod.onPostInit(this);
                } catch (e) {
                    log("mod '" + postMod.id + "' onPostInit failed: " + e);
                }
            }
        }

        g_somfService = this;
        serviceInstance = this;
        try {
            Host.Objects.registerObject(this, SOMF_OBJECT_NAME);
        } catch (e) {
            log("registerObject failed: " + e);
        }

        if (migrated || !this.stateFileExists()) {
            this.persistState(false);
        }

        ensureOverlayThemeLoaded();
        emit("framework:ready", { isChineseUI: isChineseUI });
        log("Studio One Mod Framework ready (" + registeredMods.length + " JS mods, langZh=" + (isChineseUI ? 1 : 0) + ").");
        return Host.Results.kResultOk;
    };

    SomfFrameworkService.prototype.terminate = function () {
        if (serviceInstance === this) {
            serviceInstance = null;
        }
        g_somfService = null;
        for (var i = registeredMods.length - 1; i >= 0; i--) {
            var mod = registeredMods[i];
            if (typeof mod.onTerminate === "function") {
                try {
                    mod.onTerminate(this);
                } catch (e) {}
            }
        }
        try {
            Host.Objects.unregisterObject(this);
        } catch (e) {}
        this.langZhParam = null;
        this.masterEnabledParam = null;
        this.modEnabledParams = {};
        return CCL.JS.Component.prototype.terminate.call(this);
    };

    SomfFrameworkService.prototype.stateFileExists = function () {
        try {
            return Host.IO.File(this.stateUrl).exists();
        } catch (e) {
            return false;
        }
    };

    SomfFrameworkService.prototype.bindParam = function (paramName, handler) {
        if (paramName && typeof handler === "function") {
            this.paramHandlers[paramName] = handler;
        }
    };

    SomfFrameworkService.prototype.syncSilent = function (fn) {
        var prev = this.isSyncingParams;
        this.isSyncingParams = true;
        try {
            fn();
        } finally {
            this.isSyncingParams = prev;
        }
    };

    SomfFrameworkService.prototype.syncAllParamsFromState = function () {
        var self = this;
        this.syncSilent(function () {
            if (self.masterEnabledParam) {
                self.masterEnabledParam.value = !!self.state.somfMasterEnabled;
            }
            for (var mid in self.modEnabledParams) {
                if (self.modEnabledParams.hasOwnProperty(mid) && self.modEnabledParams[mid]) {
                    self.modEnabledParams[mid].value = (self.state.modEnabled[mid] !== false);
                }
            }
            for (var i = 0; i < registeredMods.length; i++) {
                var mod = registeredMods[i];
                if (typeof mod.onSyncParams === "function") {
                    try {
                        mod.onSyncParams(self);
                    } catch (e) {}
                }
            }
        });
    };

    SomfFrameworkService.prototype.paramChanged = function (param) {
        if (!param || this.isSyncingParams) return;
        var name = "";
        try { name = String(param.name || ""); } catch (e) {}
        if (!name) return;

        var handler = this.paramHandlers[name];
        if (typeof handler === "function") {
            try {
                handler(param, this);
                return;
            } catch (e) {
                log("paramChanged '" + name + "' error: " + e);
            }
        }

        for (var i = 0; i < registeredMods.length; i++) {
            var mod = registeredMods[i];
            if (typeof mod.onParamChanged === "function") {
                try {
                    if (mod.onParamChanged(name, param, this) === true) {
                        return;
                    }
                } catch (e) {
                    log("mod '" + mod.id + "' onParamChanged '" + name + "' error: " + e);
                }
            }
        }
    };

    SomfFrameworkService.prototype.loadStateFile = function () {
        var targetUrl = null;
        var migrated = false;
        try {
            if (Host.IO.File(this.stateUrl).exists()) {
                targetUrl = this.stateUrl;
            } else if (Host.IO.File(this.legacyStateUrl).exists()) {
                targetUrl = this.legacyStateUrl;
                migrated = true;
            }
        } catch (e) {}

        if (!targetUrl) return false;

        var kv = {};
        try {
            var reader = Host.IO.openTextFile(targetUrl);
            if (!reader) return false;
            try {
                while (!reader.endOfStream) {
                    var line = reader.readLine();
                    if (!line) continue;
                    line = String(line).replace(/^\uFEFF/, "").trim();
                    if (!line || line.charAt(0) === "#") continue;
                    var eq = line.indexOf("=");
                    if (eq <= 0) continue;
                    var k = line.substring(0, eq).trim();
                    var v = line.substring(eq + 1).trim();
                    if (k) kv[k] = v;
                }
            } finally {
                reader.close();
            }
        } catch (e) {
            log("loadStateFile failed: " + e);
            return false;
        }

        this.rawState = kv;
        if (kv.seq !== undefined) {
            this.state.seq = clampInt(kv.seq, 0, 2147483647, 0);
        }
        if (kv.somf_master_enabled !== undefined) {
            this.state.somfMasterEnabled = parseBool(kv.somf_master_enabled, true);
        }
        for (var mid in this.state.modEnabled) {
            if (this.state.modEnabled.hasOwnProperty(mid)) {
                var mKey = modStateKey(mid);
                if (kv[mKey] !== undefined) {
                    this.state.modEnabled[mid] = parseBool(kv[mKey], true);
                }
            }
        }
        var schema = clampInt(kv.schema, 0, 999, 0);
        if (schema < SOMF_STATE_SCHEMA) {
            migrated = true;
        }

        for (var i = 0; i < registeredMods.length; i++) {
            var mod = registeredMods[i];
            if (typeof mod.onLoadState === "function") {
                try {
                    mod.onLoadState(kv, this);
                } catch (e) {
                    log("mod '" + mod.id + "' onLoadState failed: " + e);
                }
            }
        }

        if (migrated) {
            log("Loaded & migrated configuration to schema " + SOMF_STATE_SCHEMA + ".");
        }
        return migrated;
    };

    SomfFrameworkService.prototype.persistState = function (bumpSeq) {
        if (bumpSeq !== false) {
            this.state.seq = (this.state.seq || 0) + 1;
        }
        var lines = [
            "schema=" + SOMF_STATE_SCHEMA,
            "seq=" + this.state.seq,
            "somf_master_enabled=" + (this.state.somfMasterEnabled ? 1 : 0)
        ];
        var serializedKeys = { schema: true, seq: true, somf_master_enabled: true };
        for (var mid in this.state.modEnabled) {
            if (this.state.modEnabled.hasOwnProperty(mid)) {
                var mKey = modStateKey(mid);
                if (!serializedKeys[mKey]) {
                    serializedKeys[mKey] = true;
                    lines.push(mKey + "=" + (this.state.modEnabled[mid] !== false ? 1 : 0));
                }
            }
        }
        for (var i = 0; i < registeredMods.length; i++) {
            var mod = registeredMods[i];
            if (typeof mod.onSerializeState === "function") {
                try {
                    var pairs = mod.onSerializeState(this);
                    if (pairs) {
                        for (var k in pairs) {
                            if (pairs.hasOwnProperty(k) && !serializedKeys[k]) {
                                serializedKeys[k] = true;
                                lines.push(k + "=" + pairs[k]);
                            }
                        }
                    }
                } catch (e) {
                    log("mod '" + mod.id + "' onSerializeState failed: " + e);
                }
            }
        }

        try {
            var writer = Host.IO.createTextFile(this.stateUrl);
            if (writer) {
                try {
                    writer.writeLine(lines.join("\n"));
                } finally {
                    writer.close();
                }
            }
        } catch (e) {
            log("persistState failed: " + e);
        }
    };

    return {
        PACKAGE_ID: SOMF_PACKAGE_ID,
        RETAINED_THEME_ID: SOMF_RETAINED_THEME_ID,
        log: log,
        isZh: isZh,
        clampInt: clampInt,
        clampFloat: clampFloat,
        parseBool: parseBool,
        ensureOverlayThemeLoaded: ensureOverlayThemeLoaded,
        on: on,
        emit: emit,
        registerModManifests: registerModManifests,
        isModEnabled: isModEnabled,
        registerMod: registerMod,
        getLiveService: getLiveService,
        createService: createService,
        createEditTask: createEditTask,
        createAddIn: createAddIn
    };
})();

var g_somfService = null;

function createSomfFrameworkService() {
    return SomfRuntime.createService();
}
