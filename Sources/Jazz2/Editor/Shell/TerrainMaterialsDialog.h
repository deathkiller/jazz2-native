#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

namespace Jazz2::Editor
{
	class IEditorContext;

	/**
		@brief Shows what terrain can be drawn with, and lets it be made or corrected by hand, see @ref TerrainMaterials

		The inside and the four edges of a material are taken from the tiles of the brush, by a click on them. A material
		that was found is copied first, the copy is kept in the rules of the tile set. A piece of terrain shows right away
		how it comes out. The window stays open while the level is edited.
	*/
	void ShowTerrainMaterialsDialog(IEditorContext& session);
}

#endif
