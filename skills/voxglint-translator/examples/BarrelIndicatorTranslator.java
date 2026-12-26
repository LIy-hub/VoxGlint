package example.voxglint;

import dev.minecraftue.api.*;
import dev.minecraftue.api.RigInstance.PartPose;

/** Put a dark plate with an amber plus on the top of each vanilla barrel. No other mods or assets required. */
public final class BarrelIndicatorTranslator implements VoxGlintTranslator {
    @Override public String id() { return "example:barrel_indicator"; }
    @Override public ApiRange supportedApi() { return ApiRange.exact(1); }

    @Override
    public void register(VoxGlintRegistrar registrar) {
        Channel channel = registrar.channel();
        Mesh plate = new Mesh.Builder(Mesh.Topology.QUADS).quad(
                new Mesh.Position(-0.18f, 0, -0.18f), new Mesh.Position(-0.18f, 0, 0.18f),
                new Mesh.Position(0.18f, 0, 0.18f), new Mesh.Position(0.18f, 0, -0.18f),
                0xFFFFFFFF, 0, 15).build();
        DynamicTexture background = channel.createDynamicTexture(8, 8);
        background.clear(0xFF273039);
        DynamicTexture glow = channel.createDynamicTexture(8, 8);
        int[] pixels = new int[64];
        for (int y = 1; y <= 6; ++y) {
            for (int x = 1; x <= 6; ++x) {
                if (x == 3 || x == 4 || y == 3 || y == 4) pixels[y * 8 + x] = 0xFFFF981C;
            }
        }
        glow.writeArgbRect(0, 0, 8, 8, pixels);
        var base = Material.opaque(new Material.Dynamic(background));
        Model layered = channel.createLayeredModel(plate, base, new Material.Dynamic(glow));
        Model single = channel.createModel(plate, base);
        registrar.registerPartHook((ctx, output) -> {
            if (ctx.kind() != Translator.Kind.BLOCK_ENTITY || !ctx.typeId().equals("minecraft:barrel")) return;
            PartPose pose = PartPose.at(ctx.x() + 0.5, ctx.y() + 1.003, ctx.z() + 0.5);
            // Recheck after renderer changes. Without additive shading show only the dark plate.
            output.model(1, channel.supportsAdditiveLayers() ? layered : single, pose, Visibility.NO_SHADOW);
        });
    }
}
