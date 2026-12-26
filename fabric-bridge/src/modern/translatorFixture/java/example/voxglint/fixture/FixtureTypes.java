package example.voxglint.fixture;

import net.minecraft.resources.ResourceKey;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.entity.BlockEntityType;
import net.minecraft.world.level.block.state.BlockBehaviour;
import example.voxglint.fixture.LampMachineFixture.MachineEntity;

import java.util.Set;

final class FixtureTypes {
    private FixtureTypes() {}
    static BlockBehaviour.Properties properties(ResourceKey<Block> key) {
        return BlockBehaviour.Properties.of().setId(key);
    }

    static BlockEntityType<MachineEntity> machine(Block block) {
        return new BlockEntityType<>(MachineEntity::new, Set.of(block));
    }
}
