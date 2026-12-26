package dev.minecraftue.bridge.mixin.iris;

import dev.minecraftue.bridge.IrisCompat;
import dev.minecraftue.bridge.McIris;
import net.fabricmc.loader.api.FabricLoader;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.FieldInsnNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.spongepowered.asm.mixin.extensibility.IMixinConfigPlugin;
import org.spongepowered.asm.mixin.extensibility.IMixinInfo;

import java.io.IOException;
import java.nio.file.Files;
import java.util.List;
import java.util.Set;

public final class IrisMixinPlugin implements IMixinConfigPlugin {
    @Override
    public boolean shouldApplyMixin(String target, String mixin) {
        if (mixin.endsWith(".IrisLifecycleMixin")) {
            return hasMethods(target, "loadShaderpack()V", McIris.toggleSelector());
        }
        if (mixin.endsWith(".IrisConfigApiMixin")) {
            return hasMethods(target, "setShadersEnabledAndApply(Z)V");
        }
        if (mixin.endsWith(".IrisShaderPackListMixin")) {
            return hasVirtualPackAnchors(target);
        }
        return hasMethods(target, "applyChanges()V");
    }

    private static boolean hasMethods(String target, String... methods) {
        ClassNode type = readClass(target, ClassReader.SKIP_CODE);
        return type != null && type.methods.stream().map(method -> method.name + method.desc).toList()
                .containsAll(List.of(methods));
    }

    private static boolean hasVirtualPackAnchors(String target) {
        ClassNode type = readClass(target, 0);
        if (type == null) {
            return false;
        }
        var refresh = type.methods.stream().filter(method -> method.name.equals("refresh") && method.desc.equals("()V"))
                .findFirst().orElse(null);
        if (refresh == null) {
            return false;
        }
        String topRowDescriptor = "L" + type.name + "$TopButtonRowEntry;";
        String addEntrySelector = McIris.addEntrySelector();
        String addPackDescriptor = McIris.addPackDescriptor(type.name);
        int topRowAdd = -1;
        int packAdd = -1;
        for (int i = 0; i < refresh.instructions.size(); i++) {
            if (!(refresh.instructions.get(i) instanceof MethodInsnNode method)
                    || method.getOpcode() != Opcodes.INVOKEVIRTUAL || !method.owner.equals(type.name)) {
                continue;
            }
            if (topRowAdd < 0 && addEntrySelector.equals(method.name + method.desc)) {
                if (!(method.getPrevious() instanceof FieldInsnNode field) || field.getOpcode() != Opcodes.GETFIELD
                        || !field.owner.equals(type.name) || !field.name.equals("topButtonRow") || !field.desc.equals(topRowDescriptor)) {
                    return false;
                }
                topRowAdd = i;
            } else if (method.name.equals("addPackEntry") && method.desc.equals(addPackDescriptor)) {
                if (packAdd >= 0) {
                    return false;
                }
                packAdd = i;
            }
        }
        return McIris.insertionPoint(refresh, topRowAdd, packAdd);
    }

    private static ClassNode readClass(String target, int flags) {
        return FabricLoader.getInstance().getModContainer("iris")
                .flatMap(iris -> iris.findPath(target.replace('.', '/') + ".class"))
                .map(path -> {
                    try (var in = Files.newInputStream(path)) {
                        ClassNode type = new ClassNode();
                        new ClassReader(in).accept(type, flags | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
                        return type;
                    } catch (IOException | RuntimeException e) {
                        return null;
                    }
                }).orElse(null);
    }

    @Override
    public void postApply(String target, ClassNode type, String mixin, IMixinInfo info) {
        if (mixin.endsWith(".IrisLifecycleMixin")) {
            IrisCompat.lifecycleHookApplied();
        } else if (mixin.endsWith(".IrisShaderPackScreenMixin")) {
            IrisCompat.screenHookApplied();
        } else if (mixin.endsWith(".IrisShaderPackListMixin")) {
            IrisCompat.listHookApplied();
        } else if (mixin.endsWith(".IrisConfigApiMixin")) {
            IrisCompat.configHookApplied();
        }
    }

    @Override public void onLoad(String mixinPackage) {}
    @Override public String getRefMapperConfig() { return null; }
    @Override public void acceptTargets(Set<String> myTargets, Set<String> otherTargets) {}
    @Override public List<String> getMixins() { return null; }
    @Override public void preApply(String target, ClassNode type, String mixin, IMixinInfo info) {}
}
