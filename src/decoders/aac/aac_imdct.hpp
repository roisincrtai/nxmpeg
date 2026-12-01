#pragma once

#include <vector>

namespace nx::aac {

class Imdct {
public:
    Imdct(int output_length, double scale);

    void transform(const float *coefs, float *output);

private:
    void fft();

    int n_;
    int m_;
    int l_;
    std::vector<int> bitrev_;
    std::vector<float> fft_cos_;
    std::vector<float> fft_sin_;
    std::vector<float> pre_cos_;
    std::vector<float> pre_sin_;
    std::vector<float> post_cos_;
    std::vector<float> post_sin_;
    std::vector<float> re_;
    std::vector<float> im_;
    std::vector<float> u_;
};

}
