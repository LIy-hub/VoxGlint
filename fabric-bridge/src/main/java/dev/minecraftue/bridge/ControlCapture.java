package dev.minecraftue.bridge;

import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.InteractionHand;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.phys.BlockHitResult;
import net.minecraft.world.phys.HitResult;
import net.minecraft.world.phys.shapes.CollisionContext;
import net.minecraft.world.phys.shapes.VoxelShape;

/** Client-thread control snapshot and UE-look mailbox; host owns peer identity. */
final class ControlCapture {
    private final ControlSharedMemory.StateSnapshot shmState = new ControlSharedMemory.StateSnapshot();
    private final ControlSharedMemory.LookSample ueLook = new ControlSharedMemory.LookSample();
    private final ControlHistory history;

    ControlCapture(ControlHistory history) { this.history = history; }

    boolean canUseZeroLatencyLook(Minecraft minecraft, ControlSharedMemory controlShm, ClientLevel level, boolean terrainFailed) {
        if (controlShm == null || level == null || terrainFailed || history.isAuthoritativeLookForced()) {
            return false;
        }
        LocalPlayer player = minecraft.player;
        boolean cameraDetached = minecraft.gameRenderer != null && McView.main(minecraft.gameRenderer).isDetached();
        return RemoteControls.acceptsGameplayInput(minecraft)
                && player != null
                && !cameraDetached
                && minecraft.options.getCameraType().isFirstPerson()
                && !minecraft.options.smoothCamera
                && player.getVehicle() == null
                && !player.isSleeping()
                && minecraft.getCameraEntity() == player;
    }

    boolean applyZeroLatencyLook(Minecraft minecraft, int activeCapture, LocalTransport.Connection peer,
                                 ControlSharedMemory controlShm, ClientLevel level, boolean terrainFailed, int scene) {
        if (activeCapture == 0 || !canUseZeroLatencyLook(minecraft, controlShm, level, terrainFailed)) {
            return false;
        }
        if (!controlShm.readUeLook(ueLook)) {
            return false;
        }
        if (!history.acceptsLook(ueLook.active(), ueLook.worldSerial, scene, ueLook.captureId,
                activeCapture, ueLook.ackOverrideEpoch, ueLook.yaw, ueLook.pitch)) {
            return false;
        }
        float clampedPitch = BridgeMath.clamp(ueLook.pitch, -90.0f, 90.0f);
        LocalPlayer player = minecraft.player;
        boolean changed = player.getYRot() != ueLook.yaw || player.getXRot() != clampedPitch;
        player.setYRot(ueLook.yaw);
        player.setXRot(clampedPitch);
        player.yRotO = ueLook.yaw;
        player.xRotO = clampedPitch;
        if (changed) {
            McClient.idleLimit().ifPresent(limit -> limit.input(minecraft));
        }
        if (ueLook.lookSerial != 0) {
            peer.recordAppliedLook(activeCapture, ueLook.lookSerial);
        }
        return true;
    }

    void publishControlState(Minecraft minecraft, boolean advanceTick, boolean bumpOverride, ControlSharedMemory controlShm,
                             ClientLevel level, boolean terrainFailed, int scene, boolean selectionOutlineSupported) {
        if (controlShm == null) {
            return;
        }
        LocalPlayer player = minecraft.player;
        boolean inWorld = level != null && player != null && !terrainFailed;
        boolean paused = minecraft.isPaused();
        history.advanceTick(advanceTick, inWorld, paused, System::nanoTime);
        boolean gameplayLook = canUseZeroLatencyLook(minecraft, controlShm, level, terrainFailed);
        history.updateGameplayLook(gameplayLook, bumpOverride);

        int flags = 0;
        if (inWorld) {
            flags |= ControlSharedMemory.FLAG_IN_WORLD;
        }
        if (gameplayLook) {
            flags |= ControlSharedMemory.FLAG_GAMEPLAY_LOOK;
        }
        if (McClient.screen(minecraft) != null || McClient.overlay(minecraft) != null) {
            flags |= ControlSharedMemory.FLAG_GUI_OPEN;
        }
        if (paused) {
            flags |= ControlSharedMemory.FLAG_IS_PAUSED;
        }
        flags |= McClient.inversionFlags(minecraft);
        if (history.hasEyePose() && inWorld) {
            flags |= ControlSharedMemory.FLAG_HAS_EYE_POSE;
        }

        double d = minecraft.options.sensitivity().get() * 0.6000000238418579 + 0.20000000298023224;
        double e = d * d * d;
        double mouseFactor = (player != null && minecraft.options.getCameraType().isFirstPerson() && player.isScoping())
                ? e : e * 8.0;

        ControlSharedMemory.StateSnapshot s = shmState;
        s.worldSerial = scene;
        s.tickId = history.tickCounter();
        s.tickTimeNs = history.lastTickTimeNs();
        s.overrideEpoch = history.overrideEpoch();
        s.teleportEpoch = history.teleportEpoch();
        s.mouseFactor = mouseFactor;
        s.verticalFov = history.lastVerticalFov();
        s.aspectRatio = history.lastAspectRatio();
        s.eyeX = history.lastEyeX();
        s.eyeY = history.lastEyeY();
        s.eyeZ = history.lastEyeZ();
        s.hitBlockX = 0;
        s.hitBlockY = 0;
        s.hitBlockZ = 0;
        s.hitFace = 0;
        VoxelShape selectionOutline = null;

        if (player != null && inWorld) {
            if (player.isShiftKeyDown()) {
                flags |= ControlSharedMemory.FLAG_SNEAKING;
            }
            if (player.isSprinting()) {
                flags |= ControlSharedMemory.FLAG_SPRINTING;
            }
            if (player.isSwimming()) {
                flags |= ControlSharedMemory.FLAG_SWIMMING;
            }
            if (player.isUsingItem()) {
                flags |= ControlSharedMemory.FLAG_USING_ITEM;
            }
            s.prevX = player.xo;
            s.prevY = player.yo;
            s.prevZ = player.zo;
            s.currX = player.getX();
            s.currY = player.getY();
            s.currZ = player.getZ();
            float eyeH = player.getEyeHeight();
            history.updateEyeHeight(eyeH, advanceTick, paused);
            s.prevEyeHeight = history.prevEyeHeight();
            s.currEyeHeight = history.currEyeHeight();
            s.forcedYaw = player.getYRot();
            s.forcedPitch = player.getXRot();
            s.mainHandSwing = McScene.swing(player);
            s.mainHandEquip = history.mainHandEquip();
            s.offHandSwing = 0.0f;
            s.offHandEquip = history.offHandEquip();
            s.useAction = player.isUsingItem() ? (byte) player.getUseItem().getUseAnimation().ordinal() : 0;
            s.useProgress = player.isUsingItem() ? player.getTicksUsingItem() / 20.0f : 0.0f;
            s.mainHandModelHash = computeItemModelHash(player.getItemInHand(InteractionHand.MAIN_HAND));
            s.offHandModelHash = computeItemModelHash(player.getItemInHand(InteractionHand.OFF_HAND));

            if (!McView.hidden(minecraft) && minecraft.hitResult instanceof BlockHitResult bhr
                    && bhr.getType() == HitResult.Type.BLOCK) {
                BlockPos hitPos = bhr.getBlockPos();
                flags |= ControlSharedMemory.FLAG_HAS_BLOCK_HIT;
                s.hitBlockX = hitPos.getX();
                s.hitBlockY = hitPos.getY();
                s.hitBlockZ = hitPos.getZ();
                s.hitFace = (byte) bhr.getDirection().ordinal();
                if (selectionOutlineSupported && (flags & ControlSharedMemory.FLAG_GUI_OPEN) == 0) {
                    var cameraEntity = minecraft.getCameraEntity();
                    var context = cameraEntity == null ? CollisionContext.empty() : CollisionContext.of(cameraEntity);
                    selectionOutline = level.getBlockState(hitPos).getShape(level, hitPos, context);
                }
            }
        } else {
            history.clearEyeHeight();
            s.prevX = s.prevY = s.prevZ = 0.0;
            s.currX = s.currY = s.currZ = 0.0;
            s.prevEyeHeight = s.currEyeHeight = 0.0f;
            s.forcedYaw = s.forcedPitch = 0.0f;
            s.mainHandSwing = s.offHandSwing = s.useProgress = 0.0f;
            s.useAction = 0;
            s.mainHandModelHash = s.offHandModelHash = 0L;
        }
        s.flags = flags;
        controlShm.publishState(s, selectionOutline);
    }

    private static long computeItemModelHash(ItemStack stack) {
        if (stack.isEmpty()) {
            return 0L;
        }
        String key = BuiltInRegistries.ITEM.getKey(stack.getItem()).toString();
        long h = 0xcbf29ce484222325L;
        for (int i = 0; i < key.length(); i++) {
            h ^= key.charAt(i);
            h *= 0x100000001b3L;
        }
        return h;
    }

}
