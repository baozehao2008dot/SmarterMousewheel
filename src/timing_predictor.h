#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>

namespace smoothwheel {

struct PredictorMetrics {
    double predictedNextDtSec = 0.0;
    double linearMaeMs = 0.0;
    double gruMaeMs = 0.0;
    double blendedMaeMs = 0.0;
    double gruWeight = 0.0;
    uint64_t sampleCount = 0;
};

// Hybrid online timing predictor combining:
// 1) Damped kinematic extrapolation baseline (immediate trend tracking from tick 2)
// 2) Online Leaky NLMS linear residual corrector (fast cold-start, unconditionally stable)
// 3) Persistent-state Tiny GRU (Input=8, Hidden=16, Truncated BPTT K=24, Huber + Adam + grad clip)
//    capturing acceleration, ratchet-to-free-spin transitions, and 100+ tick coast deceleration.
class TimingPredictor {
public:
    static constexpr int kInputDim = 8;
    static constexpr int kHiddenDim = 16;
    static constexpr int kBpttWindow = 24;
    static constexpr int kLinearDim = 9; // bias + 8 features

    static constexpr double kMinDtSec = 0.006;   // 6 ms (~166 notches/sec max physical)
    static constexpr double kMaxDtSec = 0.500;   // 500 ms (0.5s idle stops prediction)
    static constexpr double kRefDtSec = 0.080;   // Reference dt for log normalization

    TimingPredictor();

    // Reset transient sequence state (hidden state, stroke counter, history) on >=0.5s idle or reversal.
    void resetSequence();

    // Reset all learned weights & statistics back to clean initial state.
    void resetModel();

    // Feed an observed inter-notch interval dtSec (from previous tick to current tick),
    // update online models if enableLearning is true, and return predicted next dtSec.
    double observeAndPredict(double dtSec, int direction, int notches, bool enableLearning);

    // Get latest diagnostic metrics.
    PredictorMetrics getMetrics() const;

    // Persist/load learned weights to/from disk (Unicode-safe std::filesystem::path).
    bool saveWeights(const std::filesystem::path& filePath) const;
    bool loadWeights(const std::filesystem::path& filePath);

private:
    struct GruStepCache {
        std::array<double, kInputDim> x{};
        std::array<double, kHiddenDim> hPrev{};
        std::array<double, kHiddenDim> z{};
        std::array<double, kHiddenDim> r{};
        std::array<double, kHiddenDim> n{};
        std::array<double, kHiddenDim> h{};
        double baseLogDt = 0.0;
        double predResidual = 0.0;
    };

    struct GruParams {
        std::array<double, kHiddenDim * kInputDim> Wz{};
        std::array<double, kHiddenDim * kHiddenDim> Uz{};
        std::array<double, kHiddenDim> bz{};

        std::array<double, kHiddenDim * kInputDim> Wr{};
        std::array<double, kHiddenDim * kHiddenDim> Ur{};
        std::array<double, kHiddenDim> br{};

        std::array<double, kHiddenDim * kInputDim> Wn{};
        std::array<double, kHiddenDim * kHiddenDim> Un{};
        std::array<double, kHiddenDim> bn{};

        std::array<double, kHiddenDim> wOut{};
        double bOut = 0.0;
    };

    static constexpr size_t kTotalGruWeights =
        3 * (kHiddenDim * kInputDim + kHiddenDim * kHiddenDim + kHiddenDim) + kHiddenDim + 1;

    static double toLogDt(double dtSec);
    static double fromLogDt(double logDt);
    static double sigmoid(double v);

    double forwardGru(const std::array<double, kInputDim>& x, double baseLogDt);
    void backwardGruAdam(double targetResidual);

    double predictLinear(const std::array<double, kLinearDim>& phi) const;
    void updateLinear(const std::array<double, kLinearDim>& phi, double targetResidual);

    double computeGruBlendWeight() const;

    // Persistent learned parameters
    GruParams gru_{};
    std::array<double, kTotalGruWeights> adamM_{};
    std::array<double, kTotalGruWeights> adamV_{};
    uint64_t adamStep_ = 0;

    std::array<double, kLinearDim> linearTheta_{};

    // Transient sequence state (preserved across 100+ tick free-spin coasts, reset after 0.5s idle)
    std::array<double, kHiddenDim> hState_{};
    std::deque<GruStepCache> bpttHistory_;
    std::array<double, kLinearDim> lastLinearPhi_{};
    bool hasPrevPrediction_ = false;
    double prevLogDt_ = 0.0;
    double prevDLogDt_ = 0.0;
    double emaLogDt_ = 0.0;
    double lastBaseLogDt_ = 0.0;
    double lastLinearPredDt_ = 0.08;
    double lastGruPredDt_ = 0.08;
    double lastBlendedPredDt_ = 0.08;
    int strokeIndex_ = 0;

    // Online error tracking
    double linearMaeSec_ = 0.025;
    double gruMaeSec_ = 0.030;
    double blendedMaeSec_ = 0.025;
    uint64_t sampleCount_ = 0;
};

} // namespace smoothwheel
