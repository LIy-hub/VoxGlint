package dev.minecraftue.bridge;

import net.minecraft.client.Camera;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.world.level.material.FogType;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import com.mojang.logging.LogUtils;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.server.packs.resources.ResourceManager;
import net.minecraft.world.level.material.Fluid;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.core.BlockPos;
import net.minecraft.tags.FluidTags;
import net.minecraft.world.level.material.FluidState;
import org.slf4j.Logger;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;

/** One immutable snapshot per atlas. No resource or registry access on compilation workers. */
final class FluidProfiles {
    static final FluidProfiles EMPTY = new FluidProfiles(Map.of());
    FluidRuns.Profile eyeFluid(ClientLevel level, Camera camera, CameraRenderState state) {
        if (this == FluidProfiles.EMPTY || !camera.isInitialized() || level == null
                || state.fogType == FogType.POWDER_SNOW) return null;
        var pos = McView.block(camera);
        var fluid = level.getFluidState(pos);
        if (fluid.isEmpty()) return proxy(level.getBlockState(pos));
        return McView.eye(camera).y < pos.getY() + fluid.getHeight(level, pos)
                ? get(fluid.getType()) : null;
    }

    private static final Logger LOG = LogUtils.getLogger();
    private final Map<Fluid, FluidRuns.Profile> profiles;

    private final Map<Block,Fluid> proxies;

    FluidProfiles(Map<Fluid, FluidRuns.Profile> profiles) {
        this(profiles, Map.of());
    }

    FluidProfiles(Map<Fluid, FluidRuns.Profile> profiles, Map<Block,Fluid> proxies) {
        this.proxies = Map.copyOf(proxies);
        this.profiles = Map.copyOf(profiles);
    }

    FluidRuns.Profile get(Fluid fluid) { return profiles.get(fluid); }

    boolean captured(FluidState fluid) {
        if (this == EMPTY) return false;
        var p = profiles.get(fluid.getType());
        return p != null && p.family() == 1;
    }

    boolean water(FluidState fluid) {
        if (this == EMPTY) return fluid.is(FluidTags.WATER);
        var p = profiles.get(fluid.getType());
        if (p != null && p.family() != 0) return p.family() == 2;
        return fluid.is(FluidTags.WATER);
    }

    boolean molten(FluidState fluid) {
        if (this == EMPTY) return fluid.is(FluidTags.LAVA);
        var p = profiles.get(fluid.getType());
        if (p != null && p.family() != 0) return p.family() == 3;
        return fluid.is(FluidTags.LAVA);
    }

    int worldFlags() {
        int result = 0;
        for (var profile : profiles.values()) {
            if (profile.custom()) result |= profile.family() == 2 ? 2 : 4;
            if (result == 6) break;
        }
        return result;
    }

    boolean hasProxies() { return !proxies.isEmpty(); }

    FluidRuns.Profile proxy(BlockState block) {
        if (proxies.isEmpty() || !block.getFluidState().isEmpty()) return null;
        var fluid = proxies.get(block.getBlock());
        return fluid == null ? null : profiles.get(fluid);
    }

    FluidState resolve(BlockState block) {
        var actual = block.getFluidState();
        if (proxies.isEmpty() || !actual.isEmpty()) return actual;
        var fluid = proxies.get(block.getBlock());
        return fluid == null ? actual : fluid.defaultFluidState();
    }

    FluidState at(BlockGetter region, BlockPos pos) {
        return proxies.isEmpty() ? region.getFluidState(pos) : resolve(region.getBlockState(pos));
    }

    static FluidProfiles load(ResourceManager resources, boolean hybridLava, boolean appearance) {
        return load(resources, hybridLava, FabricLoader.getInstance().getConfigDir().resolve("voxglint-fluids.json"), appearance);
    }

    static FluidProfiles load(ResourceManager resources, boolean hybridLava, Path overrides) {
        return load(resources, hybridLava, overrides, true);
    }

    private static FluidProfiles load(ResourceManager resources, boolean hybridLava, Path overrides, boolean appearance) {
        var definitions = new HashMap<String,JsonObject>();
        // Targets ship only profiles that have actually been exercised on that version.
        if (appearance) {
            try (var stream = FluidProfiles.class.getResourceAsStream("/assets/minecraft_ue_bridge/fluid-defaults.json")) {
                if (stream != null) {
                    var ids = new java.util.HashSet<String>();
                    for (var fluid : BuiltInRegistries.FLUID) ids.add(BuiltInRegistries.FLUID.getKey(fluid).toString());
                    var reader = new java.io.InputStreamReader(stream,java.nio.charset.StandardCharsets.UTF_8);
                    for (var e : JsonParser.parseReader(reader).getAsJsonObject().entrySet()) {
                        if (ids.contains(e.getKey())) FluidProfileConfig.overlay(definitions,e.getKey(),e.getValue().getAsJsonObject());
                    }
                }
            } catch (RuntimeException | IOException e) {
                definitions.clear();
                LOG.warn("Rejected bundled fluid definitions: {}",e.toString());
            }
        }
        String prefix = "voxglint/fluids/";
        resources.listResourceStacks("voxglint/fluids", key -> key.getPath().endsWith(".json")).forEach((key, stack) -> {
            String id = key.getNamespace() + ":" + key.getPath().substring(prefix.length(), key.getPath().length()-5);
            for (var resource : stack) {
                try (var reader = resource.openAsReader()) {
                    FluidProfileConfig.overlay(definitions,id,JsonParser.parseReader(reader).getAsJsonObject());
                } catch (IOException | RuntimeException e) {
                    LOG.warn("Rejected fluid profile {} (keeping lower priority definition): {}", key, e.toString());
                }
            }
        });
        if (Files.isRegularFile(overrides)) {
            try (var reader = Files.newBufferedReader(overrides)) {
                FluidProfileConfig.applyOverrides(definitions, JsonParser.parseReader(reader).getAsJsonObject());
            } catch (IOException | RuntimeException e) {
                LOG.warn("Rejected {} (resource profiles retained): {}", overrides, e.toString());
            }
        }
        var parsed = new HashMap<String, FluidRuns.Profile>();
        var requestedProxies = new java.util.HashSet<String>();
        for (var id : definitions.keySet()) {
            try {
                var resolved = FluidProfileConfig.resolve(definitions, id, appearance);
                if (resolved.downgraded()) LOG.warn("Renderer lacks fluid optics, keeping previous surface for {}",id);
                if (resolved.requestedProxy()) requestedProxies.add(id);
                parsed.put(id, resolved.profile());
            } catch (RuntimeException e) {
                LOG.warn("Rejected fluid inheritance {}: {}",id,e.toString());
            }
        }
        var proxies = new HashMap<Block,Fluid>();
        var candidates = new HashMap<String,Block>();
        if (!parsed.isEmpty()) {
            for (var block : BuiltInRegistries.BLOCK) {
                String id = BuiltInRegistries.BLOCK.getKey(block).toString();
                if (!parsed.containsKey(id) || !block.defaultBlockState().getFluidState().isEmpty()) continue;
                if (requestedProxies.contains(id) && id.startsWith("modern_industrialization:")
                        && block.getClass().getName().equals("aztech.modern_industrialization.fluid.MIFluidBlock")
                        && FabricLoader.getInstance().getModContainer("minecraft").orElseThrow()
                                .getMetadata().getVersion().getFriendlyString().equals("1.20.1"))
                    candidates.put(id,block);
                else LOG.warn("Block {} has no default FluidState, no block proxy selected",id);
            }
        }
        var result = new HashMap<Fluid, FluidRuns.Profile>();
        for (Fluid fluid : BuiltInRegistries.FLUID) {
            String id = BuiltInRegistries.FLUID.getKey(fluid).toString();
            var p = parsed.remove(id);
            if (p == null && id.startsWith("minecraft:")) continue;
            if (!FluidRuns.validId(id)) {
                LOG.warn("Fluid id cannot be represented, retaining legacy surface: {}", id);
                continue;
            }
            if (p == null) p = new FluidRuns.Profile(id, 0, 0xffffff, 255);
            var state = fluid.defaultFluidState();
            if (state.isEmpty()) {
                LOG.warn("Ignoring empty fluid profile {}", id);
                continue;
            }
            if ((p.family() == 2 && state.is(FluidTags.LAVA))
                    || (p.family() == 3 && (!hybridLava || state.is(FluidTags.WATER)))) {
                LOG.warn("Fluid {} has conflicting tags or lacks renderer support for family {}; using original layer", id, p.family());
                p = new FluidRuns.Profile(id, 1, 0xffffff, 255);
            }
            if (p.custom() && candidates.containsKey(id)) {
                proxies.put(candidates.get(id),fluid);
                requestedProxies.remove(id);
                LOG.info("Fluid block proxy {} active (static geometry only)",id);
            }
            result.put(fluid, p);
            LOG.info("Fluid profile {} family={} tint={} motion={}", id, p.family(), Integer.toHexString(p.tint()), p.motion());
        }
        parsed.keySet().forEach(id -> LOG.warn("Fluid not registered: {}", id));
        requestedProxies.forEach(id -> LOG.warn("No compatible block proxy for {}",id));
        return result.isEmpty() ? EMPTY : new FluidProfiles(result,proxies);
    }
}
