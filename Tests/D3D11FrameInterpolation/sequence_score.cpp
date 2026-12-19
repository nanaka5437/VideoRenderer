// Score withheld luma frames. Block SSIM excludes incomplete bottom rows.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>
using Image = std::vector<unsigned char>;
void read(std::ifstream &in, Image &img)
{
    if (!in.read((char *)img.data(), img.size()))
        throw std::runtime_error("short sequence");
}
int main(int argc, char **argv)
{
    const bool tracked = argc == 2 && std::string(argv[1]) == "--tracked";
    const bool regional = argc == 2 && std::string(argv[1]) == "--regional";
    if (argc != 1 && !regional && !tracked)
        return 1;
    std::ofstream out(tracked    ? "tracked-scores.csv"
                      : regional ? "regional-scores.csv"
                                 : "sequence-scores.csv");
    out.precision(12);
    out << "key,clip,index,method,mse,ssim,mae,delta_mae\n";
    for (auto [w, h] : std::vector<std::pair<int, int>>{{720, 480},
                                                        {960, 540},
                                                        {1280, 720},
                                                        {1440, 1080},
                                                        {1920, 1080},
                                                        {2560, 1440},
                                                        {3840, 2160},
                                                        {0, 0}})
    {
        const int n = w ? 30 : 90;
        std::string key = w ? std::to_string(w) : "long";
        if (!w)
        {
            w = 1440;
            h = 1080;
        }
        int size = w * h;
        for (std::string method : {tracked    ? "regional"
                                   : regional ? "temporal"
                                              : "adaptive",
                                   tracked    ? "tracked"
                                   : regional ? "regional"
                                              : "temporal"})
        {
            std::ifstream src(key + ".seq", std::ios::binary), mid(method + key + ".y", std::ios::binary);
            if (!src && key == "long")
                continue;
            Image ref(size), pred(size);
            std::vector<int> prev(size);
            for (int c = 0; c < 6; c++)
                for (int i = 0; i < n; i++)
                {
                    src.seekg((1LL * c * (2 * n + 1) + 2 * i + 1) * size * 3 / 2);
                    read(src, ref);
                    read(mid, pred);
                    long long se = 0, ae = 0, te = 0;
                    for (int k = 0; k < size; k++)
                    {
                        int e = int(pred[k]) - ref[k];
                        se += e * e;
                        ae += std::abs(e);
                        te += std::abs(e - prev[k]);
                        prev[k] = e;
                    }
                    double sum = 0;
                    for (int y = 0; y + 8 <= h; y += 8)
                        for (int x = 0; x < w; x += 8)
                        {
                            int a = 0, b = 0, aa = 0, bb = 0, ab = 0;
                            for (int j = 0; j < 8; j++)
                                for (int k = (y + j) * w + x; k < (y + j) * w + x + 8; k++)
                                {
                                    int u = pred[k], v = ref[k];
                                    a += u;
                                    b += v;
                                    aa += u * u;
                                    bb += v * v;
                                    ab += u * v;
                                }
                            double u = a / 64., v = b / 64.;
                            sum +=
                                (2 * u * v + 6.5025) * (2 * (ab / 64. - u * v) + 58.5225) /
                                ((u * u + v * v + 6.5025) * (aa / 64. - u * u + bb / 64. - v * v + 58.5225));
                        }
                    out << key << ',' << c << ',' << i << ',' << method << ',' << double(se) / size << ','
                        << sum / ((w / 8) * (h / 8)) << ',' << double(ae) / size << ',';
                    if (i)
                        out << double(te) / size;
                    out << '\n';
                }
            if (mid.peek() != EOF)
                throw std::runtime_error("long output");
            printf("%s %s scored\n", method.c_str(), key.c_str());
        }
    }
    return 0;
}
