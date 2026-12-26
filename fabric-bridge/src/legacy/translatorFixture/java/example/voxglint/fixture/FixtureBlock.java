package example.voxglint.fixture;

import com.mojang.serialization.MapCodec;
import net.minecraft.world.level.block.BaseEntityBlock;

abstract class FixtureBlock extends BaseEntityBlock {
    private static final MapCodec<LampMachineFixture.MachineBlock> CODEC =
            simpleCodec(LampMachineFixture.MachineBlock::new);
    FixtureBlock(Properties properties) { super(properties); }
    @Override protected MapCodec<LampMachineFixture.MachineBlock> codec() { return CODEC; }
}
