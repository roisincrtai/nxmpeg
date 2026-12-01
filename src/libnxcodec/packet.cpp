#include "libnxcodec/nxcodec.hpp"

namespace nx {

void Packet::unref() {
    *this = Packet{};
}

void subtitle_free(Subtitle &subtitle) {
    subtitle = Subtitle{};
}

}
