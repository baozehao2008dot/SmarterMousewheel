#include "timing_predictor.h"

#include <algorithm>
#include <cmath>
#include <fstream>

namespace smoothwheel {

namespace {

constexpr uint32_t kWeightMagic = 0x53574D4Cu; // 'SWML'
constexpr uint32_t kWeightVersion = 2u;        // v2: 8-dim features + H=16 GRU + kinematic baseline

double nextInitRand(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    const double u = static_cast<double>(state & 0x00FFFFFFu) / static_cast<double>(0x01000000u);
    return u * 2.0 - 1.0;
}

double huberGrad(double err, double delta = 0.20) {
    if (std::abs(err) <= delta) return err;
    return (err > 0.0) ? delta : -delta;
}

} // namespace

TimingPredictor::TimingPredictor() {
    resetModel();
}

double TimingPredictor::toLogDt(double dtSec) {
    const double clamped = std::clamp(dtSec, kMinDtSec, kMaxDtSec);
    return std::log(clamped / kRefDtSec);
}

double TimingPredictor::fromLogDt(double logDt) {
    const double clamped = std::clamp(logDt, std::log(kMinDtSec / kRefDtSec), std::log(kMaxDtSec / kRefDtSec));
    return std::clamp(kRefDtSec * std::exp(clamped), kMinDtSec, kMaxDtSec);
}

double TimingPredictor::sigmoid(double v) {
    if (v >= 0.0) {
        const double z = std::exp(-v);
        return 1.0 / (1.0 + z);
    } else {
        const double z = std::exp(v);
        return z / (1.0 + z);
    }
}

void TimingPredictor::resetSequence() {
    hState_.fill(0.0);
    bpttHistory_.clear();
    lastLinearPhi_.fill(0.0);
    hasPrevPrediction_ = false;
    prevLogDt_ = 0.0;
    prevDLogDt_ = 0.0;
    emaLogDt_ = 0.0;
    lastBaseLogDt_ = 0.0;
    strokeIndex_ = 0;
}

void TimingPredictor::resetModel() {
    uint32_t seed = 0x2468ACE1u;
    const double scaleW = std::sqrt(1.0 / static_cast<double>(kInputDim + kHiddenDim));
    const double scaleU = std::sqrt(1.0 / static_cast<double>(kHiddenDim * 2));

    for (auto& w : gru_.Wz) w = nextInitRand(seed) * scaleW;
    for (auto& w : gru_.Uz) w = nextInitRand(seed) * scaleU;
    gru_.bz.fill(0.0);

    for (auto& w : gru_.Wr) w = nextInitRand(seed) * scaleW;
    for (auto& w : gru_.Ur) w = nextInitRand(seed) * scaleU;
    gru_.br.fill(0.0);

    for (auto& w : gru_.Wn) w = nextInitRand(seed) * scaleW;
    for (auto& w : gru_.Un) w = nextInitRand(seed) * scaleU;
    gru_.bn.fill(0.0);

    // Zero output layer -> residual = 0 at cold start (falls back cleanly to kinematic baseline)
    gru_.wOut.fill(0.0);
    gru_.bOut = 0.0;

    adamM_.fill(0.0);
    adamV_.fill(0.0);
    adamStep_ = 0;

    linearTheta_.fill(0.0);

    linearMaeSec_ = 0.025;
    gruMaeSec_ = 0.030;
    blendedMaeSec_ = 0.025;
    sampleCount_ = 0;
    lastLinearPredDt_ = 0.08;
    lastGruPredDt_ = 0.08;
    lastBlendedPredDt_ = 0.08;

    resetSequence();
}

double TimingPredictor::predictLinear(const std::array<double, kLinearDim>& phi) const {
    double y = 0.0;
    for (int i = 0; i < kLinearDim; ++i) {
        y += linearTheta_[i] * phi[i];
    }
    return std::clamp(y, -1.0, 1.0);
}

void TimingPredictor::updateLinear(const std::array<double, kLinearDim>& phi, double targetResidual) {
    // Unconditionally stable Leaky NLMS
    constexpr double kMu = 0.25;
    constexpr double kEps = 0.25;
    constexpr double kDecay = 1e-4;

    double normSq = kEps;
    for (int i = 0; i < kLinearDim; ++i) {
        normSq += phi[i] * phi[i];
    }

    const double pred = predictLinear(phi);
    const double err = std::clamp(targetResidual - pred, -1.0, 1.0);
    const double step = (kMu * err) / normSq;

    for (int i = 0; i < kLinearDim; ++i) {
        const double updated = (1.0 - kDecay) * linearTheta_[i] + step * phi[i];
        if (std::isfinite(updated)) {
            linearTheta_[i] = std::clamp(updated, -3.0, 3.0);
        }
    }
}

double TimingPredictor::forwardGru(const std::array<double, kInputDim>& x, double baseLogDt) {
    GruStepCache cache;
    cache.x = x;
    cache.hPrev = hState_;
    cache.baseLogDt = baseLogDt;

    for (int i = 0; i < kHiddenDim; ++i) {
        double az = gru_.bz[i];
        double ar = gru_.br[i];
        for (int j = 0; j < kInputDim; ++j) {
            az += gru_.Wz[i * kInputDim + j] * x[j];
            ar += gru_.Wr[i * kInputDim + j] * x[j];
        }
        for (int j = 0; j < kHiddenDim; ++j) {
            az += gru_.Uz[i * kHiddenDim + j] * cache.hPrev[j];
            ar += gru_.Ur[i * kHiddenDim + j] * cache.hPrev[j];
        }
        cache.z[i] = sigmoid(az);
        cache.r[i] = sigmoid(ar);
    }

    for (int i = 0; i < kHiddenDim; ++i) {
        double an = gru_.bn[i];
        for (int j = 0; j < kInputDim; ++j) {
            an += gru_.Wn[i * kInputDim + j] * x[j];
        }
        for (int j = 0; j < kHiddenDim; ++j) {
            an += gru_.Un[i * kHiddenDim + j] * (cache.r[j] * cache.hPrev[j]);
        }
        cache.n[i] = std::tanh(an);
        cache.h[i] = (1.0 - cache.z[i]) * cache.hPrev[i] + cache.z[i] * cache.n[i];
    }

    double pred = gru_.bOut;
    for (int i = 0; i < kHiddenDim; ++i) {
        pred += gru_.wOut[i] * cache.h[i];
    }
    cache.predResidual = std::clamp(pred, -1.0, 1.0);

    hState_ = cache.h;
    bpttHistory_.push_back(cache);
    if (static_cast<int>(bpttHistory_.size()) > kBpttWindow) {
        bpttHistory_.pop_front();
    }
    return cache.predResidual;
}

void TimingPredictor::backwardGruAdam(double targetResidual) {
    if (bpttHistory_.empty()) return;

    GruParams grad{};
    const GruStepCache& last = bpttHistory_.back();
    const double dPred = huberGrad(last.predResidual - targetResidual, 0.20);

    grad.bOut = dPred;
    std::array<double, kHiddenDim> dh{};
    for (int i = 0; i < kHiddenDim; ++i) {
        grad.wOut[i] = dPred * last.h[i];
        dh[i] = dPred * gru_.wOut[i];
    }

    for (int t = static_cast<int>(bpttHistory_.size()) - 1; t >= 0; --t) {
        const GruStepCache& c = bpttHistory_[t];
        std::array<double, kHiddenDim> dPreN{};
        std::array<double, kHiddenDim> dPreZ{};
        std::array<double, kHiddenDim> dPreR{};
        std::array<double, kHiddenDim> dhPrev{};

        for (int i = 0; i < kHiddenDim; ++i) {
            const double dn = dh[i] * c.z[i];
            const double dz = dh[i] * (c.n[i] - c.hPrev[i]);
            dhPrev[i] = dh[i] * (1.0 - c.z[i]);
            dPreN[i] = dn * (1.0 - c.n[i] * c.n[i]);
            dPreZ[i] = dz * c.z[i] * (1.0 - c.z[i]);
        }

        std::array<double, kHiddenDim> dRh{};
        for (int i = 0; i < kHiddenDim; ++i) {
            grad.bn[i] += dPreN[i];
            for (int j = 0; j < kInputDim; ++j) {
                grad.Wn[i * kInputDim + j] += dPreN[i] * c.x[j];
            }
            for (int j = 0; j < kHiddenDim; ++j) {
                grad.Un[i * kHiddenDim + j] += dPreN[i] * (c.r[j] * c.hPrev[j]);
                dRh[j] += gru_.Un[i * kHiddenDim + j] * dPreN[i];
            }
        }

        for (int i = 0; i < kHiddenDim; ++i) {
            const double dr = dRh[i] * c.hPrev[i];
            dhPrev[i] += dRh[i] * c.r[i];
            dPreR[i] = dr * c.r[i] * (1.0 - c.r[i]);
        }

        for (int i = 0; i < kHiddenDim; ++i) {
            grad.br[i] += dPreR[i];
            grad.bz[i] += dPreZ[i];
            for (int j = 0; j < kInputDim; ++j) {
                grad.Wr[i * kInputDim + j] += dPreR[i] * c.x[j];
                grad.Wz[i * kInputDim + j] += dPreZ[i] * c.x[j];
            }
            for (int j = 0; j < kHiddenDim; ++j) {
                grad.Ur[i * kHiddenDim + j] += dPreR[i] * c.hPrev[j];
                grad.Uz[i * kHiddenDim + j] += dPreZ[i] * c.hPrev[j];
                dhPrev[j] += gru_.Ur[i * kHiddenDim + j] * dPreR[i];
                dhPrev[j] += gru_.Uz[i * kHiddenDim + j] * dPreZ[i];
            }
        }

        dh = dhPrev;
        double dhNormSq = 0.0;
        for (double v : dh) dhNormSq += v * v;
        if (dhNormSq < 1e-12) break;
    }

    auto forEachParam = [&](auto&& fn) {
        size_t idx = 0;
        auto applyArr = [&](auto& pArr, auto& gArr) {
            for (size_t i = 0; i < pArr.size(); ++i) {
                fn(idx++, pArr[i], gArr[i]);
            }
        };
        applyArr(gru_.Wz, grad.Wz);
        applyArr(gru_.Uz, grad.Uz);
        applyArr(gru_.bz, grad.bz);
        applyArr(gru_.Wr, grad.Wr);
        applyArr(gru_.Ur, grad.Ur);
        applyArr(gru_.br, grad.br);
        applyArr(gru_.Wn, grad.Wn);
        applyArr(gru_.Un, grad.Un);
        applyArr(gru_.bn, grad.bn);
        applyArr(gru_.wOut, grad.wOut);
        fn(idx++, gru_.bOut, grad.bOut);
    };

    double normSq = 0.0;
    forEachParam([&](size_t, double&, double& g) {
        if (!std::isfinite(g)) g = 0.0;
        normSq += g * g;
    });

    constexpr double kClipNorm = 1.0;
    const double norm = std::sqrt(normSq);
    const double scale = (norm > kClipNorm) ? (kClipNorm / norm) : 1.0;

    ++adamStep_;
    // Smoothly anneal LR from 0.012 (fast initial adaptation) down to 0.004 (steady tracking)
    const double lr = 0.004 + 0.008 * std::exp(-static_cast<double>(adamStep_) / 250.0);
    constexpr double kBeta1 = 0.9;
    constexpr double kBeta2 = 0.999;
    constexpr double kEps = 1e-8;
    constexpr double kWeightDecay = 1e-5;

    const double bc1 = 1.0 - std::pow(kBeta1, static_cast<double>(adamStep_));
    const double bc2 = 1.0 - std::pow(kBeta2, static_cast<double>(adamStep_));

    forEachParam([&](size_t idx, double& p, double& g) {
        const double gs = g * scale + kWeightDecay * p;
        adamM_[idx] = kBeta1 * adamM_[idx] + (1.0 - kBeta1) * gs;
        adamV_[idx] = kBeta2 * adamV_[idx] + (1.0 - kBeta2) * gs * gs;
        const double mHat = adamM_[idx] / bc1;
        const double vHat = adamV_[idx] / bc2;
        const double updated = p - lr * mHat / (std::sqrt(vHat) + kEps);
        if (std::isfinite(updated)) {
            p = std::clamp(updated, -5.0, 5.0);
        }
    });
}

double TimingPredictor::computeGruBlendWeight() const {
    const double ramp = std::clamp(static_cast<double>(sampleCount_) / 30.0, 0.0, 1.0);
    const double rErr = std::max(linearMaeSec_, 1e-4);
    const double gErr = std::max(gruMaeSec_, 1e-4);
    const double invR = 1.0 / (rErr * rErr);
    const double invG = 1.0 / (gErr * gErr);
    const double raw = invG / (invR + invG);
    return ramp * std::clamp(raw, 0.10, 0.95);
}

double TimingPredictor::observeAndPredict(double dtSec, int direction, int notches, bool enableLearning) {
    const double clampedDt = std::clamp(dtSec, kMinDtSec, kMaxDtSec);
    const double logDt = toLogDt(clampedDt);

    // 1) Online update using previous step's prediction vs newly observed dtSec
    if (hasPrevPrediction_) {
        const double errLin = std::abs(lastLinearPredDt_ - clampedDt);
        const double errGru = std::abs(lastGruPredDt_ - clampedDt);
        const double errBlend = std::abs(lastBlendedPredDt_ - clampedDt);

        constexpr double kMaeAlpha = 0.08;
        linearMaeSec_ = (1.0 - kMaeAlpha) * linearMaeSec_ + kMaeAlpha * errLin;
        gruMaeSec_ = (1.0 - kMaeAlpha) * gruMaeSec_ + kMaeAlpha * errGru;
        blendedMaeSec_ = (1.0 - kMaeAlpha) * blendedMaeSec_ + kMaeAlpha * errBlend;

        if (enableLearning) {
            const double targetResidual = std::clamp(logDt - lastBaseLogDt_, -1.0, 1.0);
            updateLinear(lastLinearPhi_, targetResidual);
            backwardGruAdam(targetResidual);
            ++sampleCount_;
        }
    }

    ++strokeIndex_;
    const double dLogDt = hasPrevPrediction_ ? std::clamp(logDt - prevLogDt_, -1.5, 1.5) : 0.0;
    const double ddLogDt = (strokeIndex_ >= 3) ? std::clamp(dLogDt - prevDLogDt_, -1.5, 1.5) : 0.0;
    emaLogDt_ = hasPrevPrediction_ ? (0.7 * emaLogDt_ + 0.3 * logDt) : logDt;
    const double devFromEma = std::clamp(logDt - emaLogDt_, -1.5, 1.5);
    const double strokeFeat = std::min(static_cast<double>(strokeIndex_) / 50.0, 1.0);
    const double dirFeat = (direction >= 0) ? 1.0 : -1.0;
    const double notchFeat = std::min(static_cast<double>(std::max(1, notches)), 4.0) * 0.5;
    // Smooth indicator for fast / free-spin regime (dt < 40 ms)
    const double fastRegime = sigmoid((std::log(0.040 / kRefDtSec) - logDt) * 3.0);

    // Damped kinematic extrapolation baseline: tracks acceleration/deceleration immediately from tick 2
    const double baseLogDt = logDt + 0.5 * std::clamp(dLogDt, -0.35, 0.35);

    const std::array<double, kInputDim> xGru = {
        logDt, dLogDt, ddLogDt, devFromEma, strokeFeat, dirFeat, notchFeat, fastRegime
    };
    const std::array<double, kLinearDim> phi = {
        1.0, logDt, dLogDt, ddLogDt, devFromEma, strokeFeat, dirFeat, notchFeat, fastRegime
    };

    const double linResidual = enableLearning ? predictLinear(phi) : 0.0;
    const double gruResidual = enableLearning ? forwardGru(xGru, baseLogDt) : 0.0;

    const double linPredDt = fromLogDt(baseLogDt + linResidual);
    const double gruPredDt = fromLogDt(baseLogDt + gruResidual);

    const double wGru = enableLearning ? computeGruBlendWeight() : 0.0;
    // When enableLearning is false (Pure EMA mode for A/B comparison), predict using asymmetric EMA of logDt
    const double blendedLog = enableLearning
        ? (baseLogDt + (1.0 - wGru) * linResidual + wGru * gruResidual)
        : emaLogDt_;
    double blendedDt = fromLogDt(blendedLog);

    // Physical safety guardrail
    blendedDt = std::clamp(blendedDt, clampedDt * 0.45, clampedDt * 2.2);
    blendedDt = std::clamp(blendedDt, kMinDtSec, kMaxDtSec);

    prevDLogDt_ = dLogDt;
    prevLogDt_ = logDt;
    lastBaseLogDt_ = baseLogDt;
    lastLinearPhi_ = phi;
    lastLinearPredDt_ = linPredDt;
    lastGruPredDt_ = gruPredDt;
    lastBlendedPredDt_ = blendedDt;
    hasPrevPrediction_ = true;

    return blendedDt;
}

PredictorMetrics TimingPredictor::getMetrics() const {
    PredictorMetrics m;
    m.predictedNextDtSec = lastBlendedPredDt_;
    m.linearMaeMs = linearMaeSec_ * 1000.0;
    m.gruMaeMs = gruMaeSec_ * 1000.0;
    m.blendedMaeMs = blendedMaeSec_ * 1000.0;
    m.gruWeight = computeGruBlendWeight();
    m.sampleCount = sampleCount_;
    return m;
}

bool TimingPredictor::saveWeights(const std::filesystem::path& filePath) const {
    std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;

    const uint32_t magic = kWeightMagic;
    const uint32_t ver = kWeightVersion;
    out.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
    out.write(reinterpret_cast<const char*>(&ver), sizeof(ver));
    out.write(reinterpret_cast<const char*>(&gru_), sizeof(gru_));
    out.write(reinterpret_cast<const char*>(adamM_.data()), sizeof(adamM_));
    out.write(reinterpret_cast<const char*>(adamV_.data()), sizeof(adamV_));
    out.write(reinterpret_cast<const char*>(&adamStep_), sizeof(adamStep_));
    out.write(reinterpret_cast<const char*>(linearTheta_.data()), sizeof(linearTheta_));
    out.write(reinterpret_cast<const char*>(&linearMaeSec_), sizeof(linearMaeSec_));
    out.write(reinterpret_cast<const char*>(&gruMaeSec_), sizeof(gruMaeSec_));
    out.write(reinterpret_cast<const char*>(&blendedMaeSec_), sizeof(blendedMaeSec_));
    out.write(reinterpret_cast<const char*>(&sampleCount_), sizeof(sampleCount_));
    return out.good();
}

bool TimingPredictor::loadWeights(const std::filesystem::path& filePath) {
    std::ifstream in(filePath, std::ios::binary);
    if (!in.is_open()) return false;

    uint32_t magic = 0;
    uint32_t ver = 0;
    in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    in.read(reinterpret_cast<char*>(&ver), sizeof(ver));
    if (!in.good() || magic != kWeightMagic || ver != kWeightVersion) {
        return false;
    }

    GruParams loadedGru{};
    std::array<double, kTotalGruWeights> loadedM{};
    std::array<double, kTotalGruWeights> loadedV{};
    uint64_t loadedAdamStep = 0;
    std::array<double, kLinearDim> loadedTheta{};
    double loadedLinMae = 0.025, loadedGruMae = 0.030, loadedBlendMae = 0.025;
    uint64_t loadedSamples = 0;

    in.read(reinterpret_cast<char*>(&loadedGru), sizeof(loadedGru));
    in.read(reinterpret_cast<char*>(loadedM.data()), sizeof(loadedM));
    in.read(reinterpret_cast<char*>(loadedV.data()), sizeof(loadedV));
    in.read(reinterpret_cast<char*>(&loadedAdamStep), sizeof(loadedAdamStep));
    in.read(reinterpret_cast<char*>(loadedTheta.data()), sizeof(loadedTheta));
    in.read(reinterpret_cast<char*>(&loadedLinMae), sizeof(loadedLinMae));
    in.read(reinterpret_cast<char*>(&loadedGruMae), sizeof(loadedGruMae));
    in.read(reinterpret_cast<char*>(&loadedBlendMae), sizeof(loadedBlendMae));
    in.read(reinterpret_cast<char*>(&loadedSamples), sizeof(loadedSamples));
    if (!in.good()) return false;

    gru_ = loadedGru;
    adamM_ = loadedM;
    adamV_ = loadedV;
    adamStep_ = loadedAdamStep;
    linearTheta_ = loadedTheta;
    linearMaeSec_ = loadedLinMae;
    gruMaeSec_ = loadedGruMae;
    blendedMaeSec_ = loadedBlendMae;
    sampleCount_ = loadedSamples;

    resetSequence();
    return true;
}

} // namespace smoothwheel
