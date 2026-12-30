// SPDX-License-Identifier: MIT
using Kiln;
using Xunit;
public sealed class ActionsTests {
    [Fact] public void ActionsAreDeclarativeAndTerrainOnlyByDefault() {
        var a = new TerrainToolAction { Mode = TerrainToolMode.Remove, RemoveMaterials = [8, 91] };
        Assert.True(a.TerrainOnly);
        Assert.Equal(TerrainToolMode.Remove, a.Mode);
        Assert.Equal(new byte[] { 8, 91 }, a.RemoveMaterials);
    }
    [Fact] public void EmptyMaterialSetDoesNotAuthorizeAnyTerrain() {
        Assert.Empty(new TerrainToolAction { Mode = TerrainToolMode.Add }.RemoveMaterials);
    }
    [Theory]
    [InlineData(64)]
    [InlineData(65)]
    [InlineData(105)]
    [InlineData(106)]
    [InlineData(127)]
    public void TerrainPolicyCanExtendPastTheSnapshot(int count) {
        ToolsNative.ValidateFamilySize(count,64);
    }
    [Theory]
    [InlineData(128,1)]
    [InlineData(1,65)]
    [InlineData(1,0)]
    public void PolicyStillChecksCellAndBrushBounds(int materials,int brushes) {
        Assert.Throws<ArgumentException>(() => ToolsNative.ValidateFamilySize(materials,brushes));
    }
}
