#pragma once

// A picture reader outside the allow-list (io::kAllowedPictureFormats), installed in the unit tests beside Qt's own readers. It reads
// nothing; it counts how often Qt offers it a picture's bytes, which Qt does only when it looks for a reader among every installed
// one. A read that keeps to the allow-list never offers it any.
namespace doodlebold::test {

int imageReaderSpyOffers();

}
