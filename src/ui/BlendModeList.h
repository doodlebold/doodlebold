#pragma once

class QComboBox;

namespace doodlebold {

// Fills `list` with the blend modes in the Layers panel's order and groups, each item's data its BlendMode. Pass Through, a folder's own,
// is first when asked for.
void listBlendModes(QComboBox* list, bool withPassThrough);

}
