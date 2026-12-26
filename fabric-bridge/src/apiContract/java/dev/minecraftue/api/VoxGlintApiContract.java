package dev.minecraftue.api;

import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.List;
import java.util.Map;

public final class VoxGlintApiContract {
    public static void main(String[] args) throws Exception {
        check(VoxGlintApi.API_VERSION == 1 && VoxGlintApi.ENTRYPOINT_KEY.equals("voxglint"), "API identity");
        check(ApiRange.exact(1).contains(1) && !ApiRange.exact(1).contains(2), "exact range");
        check(ApiRange.of(1, 2).contains(2) && ApiRange.atLeast(2).contains(Integer.MAX_VALUE), "inclusive bounds");
        rejects(() -> ApiRange.of(2, 1));
        rejects(() -> ApiRange.exact(0));

        var mesh = new Mesh.Builder(Mesh.Topology.QUADS).box(-1, -1, -1, 1, 1, 1, -1).build();
        check(mesh.vertices().size() == 24 && mesh.vertices().get(0).nz() == -1, "box normals");
        rejects(() -> new Mesh(Mesh.Topology.QUADS, mesh.vertices().subList(0, 3)));
        rejects(() -> new Mesh(Mesh.Topology.QUADS, java.util.Collections.nCopies(8196, mesh.vertices().get(0))));
        rejects(() -> new Mesh.Position(Float.NaN, 0, 0));
        rejects(() -> new Mesh.Position(129, 0, 0));
        rejects(() -> new Mesh.Vertex(new Mesh.Position(0, 0, 0), 1025, 0, -1, 1, 0, 0, 0, 0));
        var m = Material.opaque(new Material.White());
        rejects(() -> new Material(m.texture(), m.blendMode(), m.emissionMode(), true, false, 4));
        rejects(() -> new Material.ResourceId("INVALID"));
        var model = new Model(mesh, m);
        check(model.additive() == null && Channel.class.getMethod("supportsAdditiveLayers").isDefault()
                && Channel.class.getMethod("createLayeredModel", Mesh.class, Material.class, Material.TextureSource.class).isDefault(),
                "existing v1 model and channel implementations remain single-pass");
        var emissive = new Material.ResourceId("example:textures/glow.png");
        var layered = new Model(mesh, m, emissive);
        check(layered.mesh() == mesh && layered.material() == m && layered.additive() == emissive, "shared mesh layer");
        rejects(() -> new Model(mesh, new Material(m.texture(), Material.BlendMode.TRANSLUCENT,
                Material.EmissionMode.NONE, false, false, 3), emissive));
        var rig = new RigidRig(Map.of("cog", model));
        float half = (float) Math.sqrt(0.5);
        var root = new RigInstance.PartPose(10, 20, 30, 0, half, 0, half, 2);
        var child = root.compose(RigInstance.PartPose.at(1, 0, 0));
        check(Math.abs(child.z() - 28) < 1e-5 && child.scale() == 2, "rig pose composition");
        rejects(() -> new RigInstance(rig, root, Map.of("missing", child), Visibility.VISIBLE));

        Light point = Light.shadedLamp(1, 0, 0, 0, 0xFF123456, 800, 5);
        check(point.rgb() == 0x123456 && point.flags() == 5 && point.kind().wireValue() == 0, "shaded light");
        rejects(() -> new Light(1, Light.Kind.SPOT, 0, 0, 5, 0, 0, 0, 5, 5, 0, (byte) 0, (byte) 0, (byte) 0, 4, 0));
        rejects(() -> Light.shadedLamp(0, 0, 0, 0, 0, 1, 1));
        rejects(() -> Light.shadedLamp(1, Double.NaN, 0, 0, 0, 1, 1));
        rejects(() -> Light.shadedLamp(1, 0, 0, 0, 0, 100001, 1));

        var texture = new DynamicTexture(2, 2);
        texture.takeDirtyRects();
        var writer = new Thread(() -> texture.writeArgbRect(1, 0, 1, 1, new int[]{0x12345678}));
        writer.start();
        writer.join();
        var dirty = new DynamicTexture.Rect(1, 0, 1, 1);
        check(texture.takeDirtyRects().equals(List.of(dirty)), "dirty rectangle");
        var bytes = ByteBuffer.allocate(4);
        texture.copyBgra(dirty, bytes);
        check(Arrays.equals(bytes.array(), new byte[]{0x78, 0x56, 0x34, 0x12}), "ARGB to BGRA conversion");
        texture.clear(0xFFAABBCC);
        check(texture.takeDirtyRects().equals(List.of(new DynamicTexture.Rect(0, 0, 2, 2))), "clear dirties full texture");
        rejects(() -> texture.writeArgbRect(Integer.MAX_VALUE, 0, 1, 1, new int[]{0}));
        check(new VoxGlintApi.Capabilities(true, true, true, true).maxWorldInstances() == 2048, "extended capability");
        System.out.println("VoxGlint API v1 pure JDK contract passed");
    }

    private static void check(boolean condition, String label) {
        if (!condition) throw new AssertionError(label);
    }

    private static void rejects(Runnable body) {
        try {
            body.run();
        } catch (IllegalArgumentException expected) {
            return;
        }
        throw new AssertionError("Expected IllegalArgumentException");
    }
}
