// Copyright (c) 2026 Westward Studio. All Rights Reserved.


#include "archetype_chunk.h"

#include <stdexcept>
#include <typeindex>
#include <unordered_map>
#include <vector>

#include <gtest/gtest.h>

#include "heap_allocator.h"
#include "platform.h"
#include "component_type_info.h"
#include "entity.h"

namespace AE::Scene::Detail::Tests {
namespace {

struct TestComponent {
    int value = 0;
};

struct UnregisteredComponent {
    int value = 0;
};

class ArchetypeChunkTest : public ::testing::Test {
protected:
    Memory::HeapAllocator allocator;
    std::unordered_map<std::type_index, ComponentTypeInfo> typeInfos{
        {std::type_index(typeid(TestComponent)), MakeComponentTypeInfo<TestComponent>()}};
    ArchetypeChunk chunk{allocator, {std::type_index(typeid(TestComponent))}, typeInfos};
};

TEST_F(ArchetypeChunkTest, ReserveRow_ReturnsSequentialRowsUntilFull) {
    const std::size_t capacity = chunk.GetCapacity();
    EXPECT_GT(capacity, 0U);
    EXPECT_LE(chunk.GetAllocatedBlockBytes(), kChunkTargetBytes);
    for (std::size_t expectedRow = 0; expectedRow < capacity; ++expectedRow) {
        EXPECT_EQ(chunk.ReserveRow(Entity{}), expectedRow);
    }
    EXPECT_TRUE(chunk.IsFull());
}

#if AE_DEBUG
TEST_F(ArchetypeChunkTest, GetComponentPointer_UnregisteredComponentTypeAsserts) {
    static_cast<void>(chunk.ReserveRow(Entity{}));
    EXPECT_DEATH(
        { static_cast<void>(chunk.GetComponentPointer(std::type_index(typeid(UnregisteredComponent)), 0)); },
        "");
}
#else
TEST_F(ArchetypeChunkTest, GetComponentPointer_UnregisteredComponentTypeThrowsOutOfRange) {
    static_cast<void>(chunk.ReserveRow(Entity{}));
    EXPECT_THROW(
        { static_cast<void>(chunk.GetComponentPointer(std::type_index(typeid(UnregisteredComponent)), 0)); },
        std::out_of_range);
}
#endif

#if AE_DEBUG
TEST_F(ArchetypeChunkTest, ReserveRow_OnFullChunkAsserts) {
    const std::size_t capacity = chunk.GetCapacity();
    for (std::size_t i = 0; i < capacity; ++i) {
        static_cast<void>(chunk.ReserveRow(Entity{}));
    }
    EXPECT_DEATH({ static_cast<void>(chunk.ReserveRow(Entity{})); }, "");
}

TEST_F(ArchetypeChunkTest, VacateRow_OutOfRangeRowAsserts) {
    EXPECT_DEATH({ static_cast<void>(chunk.VacateRow(0)); }, "");
}

TEST_F(ArchetypeChunkTest, GetEntityAtRow_OutOfRangeRowAsserts) {
    EXPECT_DEATH({ static_cast<void>(chunk.GetEntityAtRow(0)); }, "");
}
#else
TEST_F(ArchetypeChunkTest, ReserveRow_OnFullChunkReturnsSentinelInsteadOfOverrunningStorage) {
    const std::size_t capacity = chunk.GetCapacity();
    for (std::size_t i = 0; i < capacity; ++i) {
        static_cast<void>(chunk.ReserveRow(Entity{}));
    }
    EXPECT_EQ(chunk.ReserveRow(Entity{}), kInvalidRow);
    EXPECT_TRUE(chunk.IsFull()); // the failed reservation must not have grown m_count further
}

TEST_F(ArchetypeChunkTest, VacateRow_OutOfRangeRowReturnsInvalidEntityInsteadOfUnderflowing) {
    EXPECT_EQ(chunk.VacateRow(0), kInvalidEntity);
    EXPECT_EQ(chunk.GetCount(), 0U);
}

TEST_F(ArchetypeChunkTest, GetEntityAtRow_OutOfRangeRowReturnsInvalidEntity) {
    EXPECT_EQ(chunk.GetEntityAtRow(0), kInvalidEntity);
}
#endif

struct SecondTestComponent {
    double a = 1.0;
    double b = 2.0;
};

struct alignas(32) AlignedTestComponent {
    float values[8]{};
};

TEST(ArchetypeChunkLayoutTest, MultipleColumnsAllocateOneContiguous16KbBlock) {
    Memory::HeapAllocator localAllocator;
    std::unordered_map<std::type_index, ComponentTypeInfo> infos{
        {std::type_index(typeid(TestComponent)), MakeComponentTypeInfo<TestComponent>()},
        {std::type_index(typeid(SecondTestComponent)), MakeComponentTypeInfo<SecondTestComponent>()},
        {std::type_index(typeid(AlignedTestComponent)), MakeComponentTypeInfo<AlignedTestComponent>()},
    };
    ArchetypeChunk multiChunk{
        localAllocator,
        {std::type_index(typeid(TestComponent)), std::type_index(typeid(SecondTestComponent)),
         std::type_index(typeid(AlignedTestComponent))},
        infos};
    EXPECT_LE(multiChunk.GetAllocatedBlockBytes(), kChunkTargetBytes);
    EXPECT_EQ(localAllocator.GetAllocatedBytes(), multiChunk.GetAllocatedBlockBytes());

    const std::size_t row = multiChunk.ReserveRow(Entity{42U, 1U});
    multiChunk.ConstructDefault(std::type_index(typeid(AlignedTestComponent)), row);
    void* const alignedPtr =
        multiChunk.GetComponentPointer(std::type_index(typeid(AlignedTestComponent)), row);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(alignedPtr) % 32U, 0U);
    EXPECT_EQ(multiChunk.GetEntities().size(), 1U);
    EXPECT_EQ(multiChunk.GetEntities()[0U], (Entity{42U, 1U}));
}

} // namespace
} // namespace AE::Scene::Detail::Tests
