package dev.minecraftue.bridge;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.Type;
import org.objectweb.asm.tree.*;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.*;

/** Read class files, never initialize the client. Check required mixins against the selected game JAR. */
public final class MinecraftTargetContract {
    private static final List<String> errors = new ArrayList<>();
    private static int methods;
    private static int anchors;

    public static void main(String[] args) throws IOException {
        String expected = args[0];
        JsonObject mod = json("fabric.mod.json");
        require(expected.equals(mod.getAsJsonObject("depends").get("minecraft").getAsString()), "Wrong mod metadata");
        require(expected.equals(json("version.json").get("id").getAsString()), "Wrong Minecraft runtime");
        verifyInput();
        var names = new HashSet<String>();
        for (var entry : mod.getAsJsonArray("mixins")) {
            JsonObject config = json(entry.getAsString());
            if (!config.get("required").getAsBoolean()) continue; // Optional vendors have separate real-JAR tests.
            for (var item : config.getAsJsonArray("client")) {
                String name = config.get("package").getAsString() + "." + item.getAsString();
                require(names.add(name), "Duplicate mixin " + name);
                verify(load(name.replace('.', '/')));
            }
        }
        require(!names.isEmpty() && methods != 0 && anchors != 0, "Empty mixin inventory");
        if (!errors.isEmpty()) throw new AssertionError(String.join("\n", errors));
        System.out.printf("Minecraft %s: %d required mixins, %d method selectors, %d bytecode anchors verified%n",
                expected, names.size(), methods, anchors);
    }

    private static void verifyInput() {
        int[] buttons = InputFixture.buttons();
        require(buttons.length == BridgeWire.MOUSE_BUTTONS, "Unverified wire mouse buttons");
        for (int i = 0; i < buttons.length; i++) {
            require(McInput.button(i) == buttons[i], "Mouse button " + i);
        }
        int[] masks = InputFixture.modifiers();
        for (int flags = 0; flags < 1 << masks.length; flags++) {
            for (int i = 0; i < masks.length; i++) {
                require(((McInput.modifiers(flags) & masks[i]) != 0) == ((flags & (1 << i)) != 0),
                        "Modifier " + i + " in " + flags);
            }
        }
        McFixtures.verifyKeyboard();
    }

    private static void verify(ClassNode mixin) throws IOException {
        var annotation = annotations(mixin.visibleAnnotations, mixin.invisibleAnnotations).stream()
                .filter(a -> a.desc.endsWith("/Mixin;")).findFirst().orElseThrow();
        List<?> targets = list(value(annotation, "value", value(annotation, "targets", null)));
        if (targets.isEmpty()) throw new AssertionError("Missing target " + mixin.name);
        for (var ref : targets) {
            var target = load(ref instanceof Type type ? type.getInternalName() : ref.toString().replace('.', '/'));
            String label = mixin.name.substring(mixin.name.lastIndexOf('/') + 1) + " -> " + target.name + " ";
            for (FieldNode f : mixin.fields) {
                for (var a : annotations(f.visibleAnnotations, f.invisibleAnnotations)) {
                    if (a.desc.endsWith("/Shadow;")) field(target, f.name, f.desc, label);
                }
            }
            for (MethodNode h : mixin.methods) {
                for (var a : annotations(h.visibleAnnotations, h.invisibleAnnotations)) {
                    if (a.desc.endsWith("/Accessor;")) {
                        Type[] args = Type.getArgumentTypes(h.desc);
                        field(target, (String) value(a, "value", ""), (args.length == 0
                                ? Type.getReturnType(h.desc) : args[0]).getDescriptor(), label);
                    } else if (a.desc.endsWith("/Invoker;") || a.desc.endsWith("/Shadow;")) {
                        String name = (String) value(a, "value", h.name);
                        require(target.methods.stream().anyMatch(m -> m.name.equals(name) && m.desc.equals(h.desc)),
                                label + name + h.desc);
                    }
                    for (Object selector : list(value(a, "method", null))) {
                        String key = (String) selector;
                        var matches = target.methods.stream()
                                .filter(m -> m.name.equals(key) || (m.name + m.desc).equals(key)).toList();
                        methods++;
                        String context = label + key + " (" + h.name + ")";
                        require(!matches.isEmpty(), context);
                        if (a.desc.endsWith("/Inject;")) {
                            int cb = h.desc.indexOf("Lorg/spongepowered/asm/mixin/injection/callback/CallbackInfo");
                            if (cb > 1) require(matches.stream().anyMatch(m -> m.desc.startsWith(h.desc.substring(0, cb) + ")")),
                                    context + " callback " + h.desc);
                        }
                        for (var point : list(value(a, "at", null))) {
                            var at = (AnnotationNode) point;
                            String member = (String) value(at, "target", "");
                            if (member.isEmpty()) continue;
                            int ordinal = (int) value(at, "ordinal", -1);
                            anchors++;
                            require(matches.stream().anyMatch(m -> count(m, member) > Math.max(0, ordinal)),
                                    context + " missing " + member + " ordinal=" + ordinal);
                        }
                    }
                }
            }
        }
    }

    private static int count(MethodNode m, String target) {
        int count = 0;
        for (AbstractInsnNode insn : m.instructions) {
            String id;
            if (insn instanceof MethodInsnNode n) id = "L" + n.owner + ";" + n.name + n.desc;
            else if (insn instanceof FieldInsnNode n) id = "L" + n.owner + ";" + n.name + ":" + n.desc;
            else continue;
            if (id.equals(target)) count++;
        }
        return count;
    }

    private static void field(ClassNode c, String name, String desc, String label) {
        require(c.fields.stream().anyMatch(f -> f.name.equals(name) && f.desc.equals(desc)), label + name + ":" + desc);
    }

    private static List<?> list(Object o) { return o == null ? List.of() : o instanceof List<?> l ? l : List.of(o); }
    private static List<AnnotationNode> annotations(List<AnnotationNode> visible, List<AnnotationNode> invisible) {
        var result = new ArrayList<AnnotationNode>();
        if (visible != null) result.addAll(visible);
        if (invisible != null) result.addAll(invisible);
        return result;
    }
    private static Object value(AnnotationNode a, String key, Object fallback) {
        if (a.values != null) for (int i = 0; i < a.values.size(); i += 2) {
            if (a.values.get(i).equals(key)) return a.values.get(i + 1);
        }
        return fallback;
    }
    private static void require(boolean ok, String error) { if (!ok) errors.add(error); }
    private static InputStream resource(String path) throws IOException {
        var input = MinecraftTargetContract.class.getResourceAsStream("/" + path);
        if (input == null) throw new FileNotFoundException(path);
        return input;
    }
    private static JsonObject json(String path) throws IOException {
        try (var reader = new InputStreamReader(resource(path), StandardCharsets.UTF_8)) {
            return JsonParser.parseReader(reader).getAsJsonObject();
        }
    }
    private static ClassNode load(String name) throws IOException {
        var node = new ClassNode();
        try (var in = resource(name + ".class")) {
            new ClassReader(in).accept(node, ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
        }
        return node;
    }
}
