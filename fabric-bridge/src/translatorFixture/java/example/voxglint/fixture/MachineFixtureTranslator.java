package example.voxglint.fixture;

import dev.minecraftue.api.ApiRange;
import dev.minecraftue.api.Channel;
import dev.minecraftue.api.Light;
import dev.minecraftue.api.Material;
import dev.minecraftue.api.Mesh;
import dev.minecraftue.api.Model;
import dev.minecraftue.api.RigInstance;
import dev.minecraftue.api.RigInstance.PartPose;
import dev.minecraftue.api.Visibility;
import dev.minecraftue.api.VoxGlintRegistrar;
import dev.minecraftue.api.VoxGlintTranslator;

import java.util.Map;

/** Independent casing, rotor, indicator panel and point light submitted through Translator v1. */
public final class MachineFixtureTranslator implements VoxGlintTranslator {
    @Override public String id() { return "voxglint_fixture:machine"; }
    @Override public ApiRange supportedApi() { return ApiRange.exact(1); }

    @Override
    public void register(VoxGlintRegistrar registrar) {
        var channel = registrar.channel();
        var white = Material.opaque(new Material.White());
        var casing = channel.createModel(new Mesh.Builder(Mesh.Topology.QUADS)
                .box(-0.32f, 0.25f, -0.32f, 0.32f, 0.70f, 0.32f, 0xFF455667).build(), white);
        var rotor = channel.createModel(new Mesh.Builder(Mesh.Topology.QUADS)
                .box(-0.21f, -0.045f, -0.035f, 0.21f, 0.045f, 0.035f, 0xFFECB44A)
                .box(-0.045f, -0.21f, -0.035f, 0.045f, 0.21f, 0.035f, 0xFFECB44A).build(), white);
        var rig = channel.createRigidRig(Map.of("casing", casing, "rotor", rotor));
        Mesh panel = new Mesh.Builder(Mesh.Topology.QUADS).quad(new Mesh.Position(-0.14f, 0.77f, 0.12f),
                new Mesh.Position(0.14f, 0.77f, 0.12f), new Mesh.Position(0.14f, 0.88f, 0.12f),
                new Mesh.Position(-0.14f, 0.88f, 0.12f), 0xFFFFFFFF, 0, 15).build();
        Model offPanel = panel(channel, panel, new Material.Dynamic(texture(channel, 0xFF20272B)), false);
        Model onPanel = panel(channel, panel, new Material.Dynamic(texture(channel, 0xFFFF9F38)), true);
        Model missingPanel = panel(channel, panel,
                new Material.ResourceId("voxglint_fixture:textures/missing-fixture-panel.png"), true);

        registrar.claimBlockEntity(LampMachineFixture.TYPE, 100, (context, output) -> {
            var machine = (LampMachineFixture.MachineEntity) context.source();
            if (machine.mode() == LampMachineFixture.Mode.HIDE) return;
            boolean running = machine.running();
            double angle = running ? ((machine.gameTime() % 40 + context.partialTick()) / 40) * (2 * Math.PI) : 0;
            var root = PartPose.at(context.x() + 0.5, context.y(), context.z() + 0.5);
            var rotorPose = new PartPose(0, 0.47, 0.37, 0, 0, (float) Math.sin(angle / 2), (float) Math.cos(angle / 2), 1);
            output.rig(1, new RigInstance(rig, root, Map.of("rotor", rotorPose), Visibility.VISIBLE));
            Model statusPanel = machine.mode() == LampMachineFixture.Mode.MISSING_TEXTURE ? missingPanel
                    : running ? onPanel : offPanel;
            output.model(2, statusPanel, root, Visibility.NO_SHADOW);
            if (running) {
                output.light(Light.shadedLamp(1, root.x(), root.y() + 0.83, root.z() + 0.12, 0xFF9F38, 650, 5));
            }
            // Fail after attempting both resources so the test can detect partial output and stale lights.
            if (machine.mode() == LampMachineFixture.Mode.CALLBACK_EXCEPTION) {
                throw new IllegalStateException("Intentional Translator fixture failure");
            }
        });
    }

    private static dev.minecraftue.api.DynamicTexture texture(Channel channel, int color) {
        var texture = channel.createDynamicTexture(8, 8);
        texture.clear(color);
        return texture;
    }

    private static Model panel(Channel channel, Mesh mesh, Material.TextureSource texture, boolean lit) {
        return channel.createModel(mesh, new Material(texture, Material.BlendMode.MASKED,
                lit ? Material.EmissionMode.FULLBRIGHT : Material.EmissionMode.NONE, false, false, 0));
    }
}
