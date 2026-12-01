#pragma once

#include <cstdint>

namespace nx {

struct Rational {
    int num = 0;
    int den = 1;
};

constexpr Rational TIME_BASE_Q{1, 1000000};

inline double q2d(Rational a) {
    return a.den == 0 ? 0.0 : static_cast<double>(a.num) / static_cast<double>(a.den);
}

inline Rational inv_q(Rational a) {
    return {a.den, a.num};
}

std::int64_t rescale(std::int64_t a, std::int64_t b, std::int64_t c);
std::int64_t rescale_q(std::int64_t a, Rational bq, Rational cq);

}
