package dev.minecraftue.bridge;

import com.mojang.logging.LogUtils;
import dev.minecraftue.bridge.diag.JsonWriter;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.components.AbstractSelectionList;
import org.slf4j.Logger;

import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.List;
import java.util.Map;
import java.util.Optional;

/** Adapts Iris on the Minecraft render thread. Iris stays optional at compile time and at startup. */
public final class IrisCompat {
    private static final Logger LOGGER = LogUtils.getLogger();
    private static final String IRIS = "net.irisshaders.iris.";
    private static final String PACK_LIST = IRIS + "gui.element.ShaderPackSelectionList";
    private static final boolean INSTALLED = FabricLoader.getInstance().isModLoaded("iris");
    private static volatile boolean lifecycleHook;
    private static volatile boolean screenHook;
    private static volatile boolean listHook;
    private static volatile boolean configHook;
    private static Core core;

    public interface VirtualPackList {
        Object voxGlint$virtualPack();
    }

    private IrisCompat() {}

    public static void lifecycleHookApplied() { lifecycleHook = true; }
    public static void screenHookApplied() { screenHook = true; }
    public static void listHookApplied() { listHook = true; }
    public static void configHookApplied() { configHook = true; }

    static Map<String, Object> adaptationStatus(boolean voxGlintActive) {
        String version = FabricLoader.getInstance().getModContainer("iris")
                .map(container -> container.getMetadata().getVersion().getFriendlyString()).orElse("");
        String backend = McGpu.backend();
        Boolean shadersEnabled = null, packLoaded = null, pipelineActive = null;
        String state;
        if (!INSTALLED) state = "not-installed";
        else if (backend == null) state = "backend-not-ready";
        else if (!"OpenGL".equals(backend)) state = "inactive-on-this-backend";
        else if (!lifecycleHook) state = "required-lifecycle-hook-not-observed";
        else if (core == null) state = "pipeline-binding-not-observed";
        else {
            try {
                shadersEnabled = core.enabled();
                packLoaded = core.hasLoadedPack();
                pipelineActive = core.pipelineActive();
                state = pipelineActive ? "iris-pipeline-active" : "iris-pipeline-idle";
            } catch (ReflectiveOperationException | RuntimeException | LinkageError failure) {
                state = "pipeline-probe-failed: " + failure.getClass().getSimpleName();
            }
        }
        return JsonWriter.object("id", "iris", "installedVersion", version,
                "matrixVersion", McIris.VERSION, "backend", backend, "lifecycleHook", lifecycleHook,
                "configHook", configHook, "packScreenHook", screenHook, "packListHook", listHook,
                "settingsEntry", screenHook && listHook && lifecycleHook && "OpenGL".equals(backend)
                        ? (ScreenAccess.INSTANCE == null ? "layout-binding-failed" : "hooks-and-layout-observed")
                        : "prerequisites-not-observed",
                "coreBound", core != null, "shadersEnabled", shadersEnabled, "shaderPackLoaded", packLoaded,
                "irisPipelineActive", pipelineActive, "voxGlintActive", voxGlintActive,
                "state", state, "screenValidation", "unverified", "recovery", "restore the Minecraft window before reactivating Iris");
    }

    static boolean usesIris() {
        return INSTALLED && "OpenGL".equals(McGpu.backend());
    }

    static boolean hasStartupPack() throws ReflectiveOperationException {
        return usesIris() && access().enabled() && access().packName() != null;
    }

    record Suspension(McGpu.Fence fence, boolean enabled) {
        void restore() throws ReflectiveOperationException {
            if (enabled) {
                access().setEnabled(true);
                syncVisibleShaderScreen(true);
            }
        }
    }

    static Suspension suspendShaders() throws ReflectiveOperationException {
        if (!usesIris()) {
            return null;
        }
        Core iris = access();
        if (!lifecycleHook) {
            throw new IllegalStateException("Iris shader loading guard was not applied");
        }
        boolean enabled = iris.enabled();
        if (!enabled && !iris.hasLoadedPack() && !iris.pipelineActive()) {
            return null;
        }
        iris.setEnabled(false);
        try {
            if (iris.enabled() || iris.hasLoadedPack() || iris.pipelineActive()) {
                throw new IllegalStateException("Iris still has shaders enabled after reload");
            }
            syncVisibleShaderScreen(false);
            LOGGER.info("Iris shaders released for VoxGlint");
            return new Suspension(McGpu.fence(), enabled);
        } catch (ReflectiveOperationException | RuntimeException e) {
            if (enabled) {
                iris.setEnabled(true);
            }
            throw e;
        }
    }

    public static boolean deferEnable() {
        if (!RenderModeController.INSTANCE.blocksIrisActivation() || !usesIris()) {
            return false;
        }
        try {
            Core iris = access();
            String name = iris.packName();
            if (name != null) {
                queuePack(iris, name, null);
            }
            return true;
        } catch (ReflectiveOperationException e) {
            LOGGER.warn("Could not read the Iris pack selection", e);
            return true;
        }
    }

    public static boolean deferConfigReload() {
        if (!RenderModeController.INSTANCE.blocksIrisActivation() || !usesIris()) {
            return false;
        }
        try {
            Core iris = access();
            if (!iris.enabled()) {
                return false;
            }
            String name = iris.packName();
            iris.keepDisabled();
            if (name != null) {
                queuePack(iris, name, null);
            }
        } catch (ReflectiveOperationException e) {
            LOGGER.warn("Could not defer the Iris configuration reload", e);
        }
        return true;
    }

    public static boolean deferSelection(Object screen) {
        if (!usesIris()) {
            return false;
        }
        ScreenAccess ui = ScreenAccess.INSTANCE;
        if (ui == null) {
            return false; // The low-level shader load guard still enforces exclusivity.
        }
        try {
            AbstractSelectionList<?> list = ui.list(screen);
            var mode = RenderModeController.INSTANCE;
            if (isVirtualPack(list, list.getSelected())) {
                if (!mode.active() && mode.toggle()) {
                    LOGGER.info("VoxGlint requested from the Iris shader list");
                }
                try {
                    ui.setTopEnabled(list, access().enabled());
                } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
                    LOGGER.debug("Could not refresh the Iris toggle", e);
                }
                return true; // Only real entries may reach Iris's pack loader.
            }
            if (!mode.blocksIrisActivation() || !ui.enabled(list)) {
                return false;
            }
            Core iris = access();
            String name = ui.packName(list.getSelected());
            if (name == null) {
                name = iris.packName();
            }
            if (name != null) {
                queuePack(iris, name, screen);
            }
            return true;
        } catch (ReflectiveOperationException | RuntimeException e) {
            LOGGER.debug("Iris shader list layout changed", e);
            return false;
        }
    }

    public static Object addVirtualPack(AbstractSelectionList<?> list) {
        if (!screenHook || !lifecycleHook || !RenderModeController.INSTANCE.available() || !usesIris()) {
            return null;
        }
        ScreenAccess ui = ScreenAccess.INSTANCE;
        if (ui == null) {
            return null;
        }
        List<?> entries = list.children();
        try {
            if (entries.size() != 1 || entries.get(0) != ui.topButtonRow.invoke(list)) {
                return null;
            }
            // Iris 1.8.8 returns void. Capture the inserted object so a real pack with the same name stays distinct.
            ui.addPackEntry.invoke(list, 1, "VoxGlint");
            if (entries.size() != 2 || !ui.packName.getDeclaringClass().isInstance(entries.get(1))) {
                throw new IllegalStateException("Iris did not append exactly one shader pack");
            }
            return entries.get(1);
        } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
            LOGGER.debug("Could not add the optional VoxGlint entry to the Iris list", e);
            return null;
        }
    }

    public static void selectVirtualPackWhileActive(AbstractSelectionList<?> list) {
        if (RenderModeController.INSTANCE.enteringOrActive() && list.children().size() > 1) {
            if (isVirtualPack(list, list.children().get(1))) {
                try {
                    ScreenAccess.INSTANCE.selectIndex.invoke(list, 1);
                    list.setScrollAmount(0);
                } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
                    LOGGER.debug("Could not select the active VoxGlint entry", e);
                }
            }
        }
    }

    private static boolean isVirtualPack(AbstractSelectionList<?> list, Object entry) {
        return entry != null && list instanceof VirtualPackList packs && entry == packs.voxGlint$virtualPack();
    }

    private static void syncVisibleShaderScreen(boolean enabled) {
        if (!screenHook) {
            return;
        }
        ScreenAccess ui = ScreenAccess.INSTANCE;
        var screen = McClient.screen(Minecraft.getInstance());
        if (ui != null && ui.screen.isInstance(screen)) {
            try {
                ui.setTopEnabled(ui.list(screen), enabled);
                ui.refresh.invoke(screen);
            } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
                LOGGER.debug("Could not sync the Iris toggle after a renderer change", e);
            }
        }
    }

    private static void queuePack(Core iris, String name, Object screen) {
        RenderModeController.INSTANCE.enableIrisAfterRetirement(() -> {
            iris.apply(name);
            if (screen != null && McClient.screen(Minecraft.getInstance()) == screen) {
                ScreenAccess.INSTANCE.refresh(screen, name, iris.enabled());
            }
            LOGGER.info("Iris pack {} applied on the Minecraft window (loaded={}, pipelineActive={})",
                    name, iris.hasLoadedPack(), iris.pipelineActive());
        });
    }

    private static Core access() throws ReflectiveOperationException {
        if (core == null) {
            core = new Core();
        }
        return core;
    }

    private static Class<?> type(String name) throws ClassNotFoundException {
        return Class.forName(name, false, IrisCompat.class.getClassLoader());
    }

    private static final class Core {
        private final Method api = type(IRIS + "api.v0.IrisApi").getMethod("getInstance");
        private final Method apiConfig = api.getReturnType().getMethod("getConfig");
        private final Method isPackInUse = api.getReturnType().getMethod("isShaderPackInUse");
        private final Method applyEnabled = apiConfig.getReturnType().getMethod("setShadersEnabledAndApply", boolean.class);
        private final Class<?> iris = type(IRIS + "Iris");
        private final Method getConfig = iris.getMethod("getIrisConfig");
        private final Method loadedPack = iris.getMethod("getCurrentPack");
        private final Method clearOptions = iris.getMethod("clearShaderPackOptionQueue");
        private final Method enabled = getConfig.getReturnType().getMethod("areShadersEnabled");
        private final Method getPackName = getConfig.getReturnType().getMethod("getShaderPackName");
        private final Method setPackName = getConfig.getReturnType().getMethod("setShaderPackName", String.class);
        private final Method setEnabled = getConfig.getReturnType().getMethod("setShadersEnabled", boolean.class);
        private final Method saveConfig = getConfig.getReturnType().getMethod("save");

        Core() throws ReflectiveOperationException {}

        boolean enabled() throws ReflectiveOperationException {
            return (boolean) enabled.invoke(getConfig.invoke(null));
        }

        boolean hasLoadedPack() throws ReflectiveOperationException {
            return ((Optional<?>) loadedPack.invoke(null)).isPresent();
        }

        boolean pipelineActive() throws ReflectiveOperationException {
            return (boolean) isPackInUse.invoke(api.invoke(null));
        }

        String packName() throws ReflectiveOperationException {
            return (String) ((Optional<?>) getPackName.invoke(getConfig.invoke(null))).orElse(null);
        }

        void setEnabled(boolean enable) throws ReflectiveOperationException {
            applyEnabled.invoke(apiConfig.invoke(api.invoke(null)), enable);
        }

        void keepDisabled() throws ReflectiveOperationException {
            Object config = getConfig.invoke(null);
            setEnabled.invoke(config, false);
            saveConfig.invoke(config);
        }

        void apply(String name) throws ReflectiveOperationException {
            if (!name.equals(packName())) {
                clearOptions.invoke(null);
            }
            setPackName.invoke(getConfig.invoke(null), name);
            setEnabled(true);
        }
    }

    private static final class ScreenAccess {
        static final ScreenAccess INSTANCE = find();
        private final Class<?> screen = type(IRIS + "gui.screen.ShaderPackScreen");
        private final Field packList = screen.getDeclaredField("shaderPackList");
        private final Method refresh = screen.getMethod("refreshForChangedPack");
        private final Method topButtonRow = type(PACK_LIST).getMethod("getTopButtonRow");
        private final Field shadersEnabled = topButtonRow.getReturnType().getField("shadersEnabled");
        private final Method setTopEnabled = topButtonRow.getReturnType().getMethod("setShadersEnabled", boolean.class);
        private final Method packName = type(PACK_LIST + "$ShaderPackEntry").getMethod("getPackName");
        private final Method addPackEntry = type(PACK_LIST).getMethod("addPackEntry", int.class, String.class);
        private final Method selectIndex = type(PACK_LIST).getMethod("select", int.class);
        private final Method setApplied = type(PACK_LIST).getMethod("setApplied", packName.getDeclaringClass());

        private ScreenAccess() throws ReflectiveOperationException { packList.setAccessible(true); }

        private static ScreenAccess find() {
            try {
                return new ScreenAccess();
            } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
                return null;
            }
        }

        AbstractSelectionList<?> list(Object owner) throws IllegalAccessException {
            return (AbstractSelectionList<?>) packList.get(owner);
        }

        boolean enabled(AbstractSelectionList<?> list) throws ReflectiveOperationException {
            return shadersEnabled.getBoolean(topButtonRow.invoke(list));
        }

        void setTopEnabled(AbstractSelectionList<?> list, boolean enabled) throws ReflectiveOperationException {
            setTopEnabled.invoke(topButtonRow.invoke(list), enabled);
        }

        String packName(Object entry) throws ReflectiveOperationException {
            return packName.getDeclaringClass().isInstance(entry) ? (String) packName.invoke(entry) : null;
        }

        void refresh(Object owner, String name, boolean enabled) throws ReflectiveOperationException {
            // Restoring the native framebuffer may have rebuilt the screen during UE shutdown.
            AbstractSelectionList<?> list = list(owner);
            setTopEnabled(list, enabled);
            selectRealPack(list, name);
            refresh.invoke(owner);
        }

        private void selectRealPack(AbstractSelectionList<?> list, String name) throws ReflectiveOperationException {
            List<?> entries = list.children();
            for (int i = 0; i < entries.size(); i++) {
                Object entry = entries.get(i);
                if (!isVirtualPack(list, entry) && name.equals(packName(entry))) {
                    selectIndex.invoke(list, i);
                    setApplied.invoke(list, entry);
                    return;
                }
            }
        }
    }
}
