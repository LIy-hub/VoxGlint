package dev.minecraftue.bridge;

import com.mojang.blaze3d.vertex.PoseStack;
import dev.minecraftue.bridge.mixin.GameRendererAccessor;
import dev.minecraftue.bridge.mixin.LevelExtractorAccessor;
import dev.minecraftue.bridge.mixin.ScreenEffectRendererAccessor;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.player.LocalPlayer;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.state.level.PlayerRenderState;
import net.minecraft.client.renderer.texture.MissingTextureAtlasSprite;
import net.minecraft.resources.Identifier;
import net.minecraft.util.ARGB;
import net.minecraft.world.level.block.entity.SignBlockEntity;
import net.minecraft.world.level.block.entity.SignText;
import net.minecraft.world.level.block.entity.SignTextSlot;
import net.minecraft.world.level.block.state.BlockState;
import org.joml.Vector3fc;

import java.util.List;
import java.util.stream.IntStream;

final class McScene {
    private McScene() {}
    // ModelBakery now keeps both standard and OIT destroy stages private. UE samples the standard atlas.
    static final List<Identifier> CRACK_TEXTURES = IntStream.range(0, BridgeWire.CRACK_STAGES)
            .mapToObj(i -> Identifier.withDefaultNamespace("textures/block/destroy_stage_" + i + ".png")).toList();
    static Identifier intentionalMissing() { return MissingTextureAtlasSprite.getLocation(); }
    static int skyRgb(Vector3fc color) { return ARGB.colorFromVector3f(color) & 0xffffff; }
    static SignText front(SignBlockEntity sign) { return sign.getText(SignTextSlot.FRONT); }
    static SignText back(SignBlockEntity sign) { return sign.getText(SignTextSlot.BACK); }
    static float swing(LocalPlayer player) { return player.getSwingAnimation(1.0f); }
    static BlockState blocking(LocalPlayer player, Camera camera) {
        return LevelExtractorAccessor.minecraftUe$blocking(player, camera.getCullFrustum());
    }

    private static PlayerRenderState state(GameRenderer renderer) {
        return renderer.gameRenderState().levelRenderState.playerRenderState;
    }
    static Identifier postEffect(GameRenderer renderer) { return renderer.spectatedEntityPostEffect(); }
    static boolean effectActive(GameRenderer renderer) {
        return ((GameRendererAccessor) renderer).minecraftUe$effectActive();
    }
    static float spinningAngle(GameRenderer renderer, float tick) { return state(renderer).spinningEffectAngle; }
    static boolean activating(GameRenderer renderer) { return state(renderer).itemActivation != null; }
    static void submitHands(Minecraft client, float tick, PoseStack pose, SubmitNodeCollector submits) {
        var state = state(client.gameRenderer);
        if (state.hasPlayer) {
            client.gameRenderer.firstPersonHandsAndItemsRenderer.submitHandsWithItems(tick, pose, submits, state,
                    state.firstPersonHandsAndItems);
        }
    }
    static void submitActivation(GameRenderer renderer, float tick, SubmitNodeCollector submits) {
        var screen = ((GameRendererAccessor) renderer).minecraftUe$getScreenEffectRenderer();
        ((ScreenEffectRendererAccessor) screen).minecraftUe$renderItemActivationAnimation(
                state(renderer), new PoseStack(), tick, submits);
    }
}
