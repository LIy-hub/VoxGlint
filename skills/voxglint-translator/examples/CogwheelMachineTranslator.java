package example.voxglint;

import dev.minecraftue.api.*;
import dev.minecraftue.api.RigInstance.PartPose;

import java.util.Arrays;
import java.util.Map;

public final class CogwheelMachineTranslator implements VoxGlintTranslator {
    private static final String MACHINE_TYPE = "examplemachines:cogwheel_machine";

    @Override
    public String id() { return "examplemachines:cogwheel"; }

    @Override
    public ApiRange supportedApi() { return ApiRange.exact(1); }

    @Override
    public void register(VoxGlintRegistrar registrar) {
        Channel channel = registrar.channel();
        Material white = Material.opaque(new Material.White());
        Model casing = box(channel, white, -0.40f, 0, -0.34f, 0.40f, 0.60f, 0.34f, 0xFF3F5360);
        Model cog = createCog(channel, white);
        Model shade = box(channel, new Material(new Material.White(), Material.BlendMode.MASKED,
                Material.EmissionMode.LOW, false, false, 0), -0.12f, 0.64f, -0.12f, 0.12f, 0.84f, 0.12f, 0xFFFFBE64);
        RigidRig rig = channel.createRigidRig(Map.of("casing", casing, "cog", cog));

        DynamicTexture indicator = channel.createDynamicTexture(16, 8);
        indicator.clear(0xFF14202B);
        Material display = new Material(new Material.Dynamic(indicator), Material.BlendMode.MASKED,
                Material.EmissionMode.FULLBRIGHT, false, false, 0);
        Model panel = box(channel, display, -0.15f, 0.30f, -0.36f, 0.15f, 0.44f, -0.34f, -1);
        registrar.claimBlockEntity(MACHINE_TYPE, 100, new Machine(rig, panel, indicator));
        registrar.registerPartHook((context, output) -> {
            if (context.kind() != Translator.Kind.BLOCK_ENTITY || !context.typeId().equals(MACHINE_TYPE)) return;
            double x = context.x() + 0.5, z = context.z() + 0.5;
            output.model(1, shade, PartPose.at(x, context.y(), z), Visibility.NO_SHADOW);
            if (context.channel().capabilities().apiLights()) {
                output.light(Light.shadedLamp(1, x, context.y() + 0.75, z, 0xFFC174, 650, 5));
            }
        });
    }

    private static Model box(Channel channel, Material material, float x0, float y0, float z0,
                             float x1, float y1, float z1, int color) {
        return channel.createModel(new Mesh.Builder(Mesh.Topology.QUADS).box(x0, y0, z0, x1, y1, z1, color).build(), material);
    }

    private static Model createCog(Channel channel, Material material) {
        var builder = new Mesh.Builder(Mesh.Topology.QUADS);
        builder.box(-0.15f, -0.15f, -0.06f, 0.15f, 0.15f, 0.06f, 0xFFC18B46);
        builder.box(-0.22f, -0.06f, -0.04f, 0.22f, 0.06f, 0.04f, 0xFFE0AD64);
        builder.box(-0.06f, -0.22f, -0.04f, 0.06f, 0.22f, 0.04f, 0xFFE0AD64);
        return channel.createModel(builder.build(), material);
    }

    private static final class Machine implements Translator {
        private final RigidRig rig;
        private final Model panel;
        private final DynamicTexture indicator;
        private final int[] column = new int[4];
        private long start = System.nanoTime();
        private int litColumn = -1;

        private Machine(RigidRig rig, Model panel, DynamicTexture indicator) {
            this.rig = rig;
            this.panel = panel;
            this.indicator = indicator;
        }

        @Override
        public void translate(Context context, FrameOutput output) {
            long elapsed = System.nanoTime() - start;
            double angle = (elapsed % 2_000_000_000L) * (Math.PI / 1_000_000_000.0);
            PartPose root = PartPose.at(context.x() + 0.5, context.y(), context.z() + 0.5);
            PartPose wheel = new PartPose(0, 0.34, 0.36, 0, 0,
                    (float) Math.sin(angle * 0.5), (float) Math.cos(angle * 0.5), 1);
            output.rig(1, new RigInstance(rig, root, Map.of("cog", wheel), Visibility.VISIBLE));
            output.model(2, panel, root, Visibility.NO_SHADOW);

            int nextColumn = (int) (elapsed / 100_000_000L % indicator.width());
            if (nextColumn == litColumn) return;
            if (litColumn >= 0) {
                Arrays.fill(column, 0xFF14202B);
                indicator.writeArgbRect(litColumn, 2, 1, 4, column);
            }
            Arrays.fill(column, 0xFF59E4BF);
            indicator.writeArgbRect(nextColumn, 2, 1, 4, column);
            litColumn = nextColumn;
        }

        @Override
        public void onWorldReset(Channel channel) {
            start = System.nanoTime();
            litColumn = -1;
            indicator.clear(0xFF14202B);
        }
    }
}
