// Battery for the C++ port of src/neurons.js's createPerceptron —
// predict for arbitrary weights/bias and train() (port run 7,
// slice 2).
//
// The expectations in test_neurons_cases.h were produced by the JS
// oracle (dist/iroh-node.js), never hand-derived: update counts,
// post-training weights and bias (serialized with ECMAScript number
// formatting), and predict outcomes. The sample sets are defined
// below, mirroring the generator and tests/analyze.test.js: set A
// is that test's synthetic task verbatim (label 1 when the calls
// feature exceeds 0.5); set B exercises the object form
// (featuresToArray) through train; set C is contradictory labels on
// identical features, which can never reach a zero-error epoch.
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_neurons.cpp -o test_neurons && ./test_neurons
// (or `make test` in this directory).

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "iroh_analyze.hpp"
#include "test_neurons_cases.h"

using namespace iroh;

static int g_checks = 0;
static int g_failures = 0;

static void checkStrEq(const std::string& actual, const std::string& expected,
                       const char* what, const char* name) {
  g_checks += 1;
  if (actual == expected) return;
  g_failures += 1;
  std::fprintf(stderr, "FAIL %s (%s):\n  expected: %s\n  actual:   %s\n",
               name, what, expected.c_str(), actual.c_str());
}

static std::string weightsJson(const Perceptron& p) {
  Json::Array arr;
  for (int i = 0; i < 5; ++i) arr.push_back(mkJsonNum(p.weights[i]));
  return analyzeJsonStringify(mkJsonArr(std::move(arr)));
}

static std::string predictJson(const PerceptronPrediction& r) {
  Json::Object o;
  o.emplace_back("score", mkJsonNum(r.score));
  o.emplace_back("label", mkJsonStr(r.label));
  return analyzeJsonStringify(mkJsonObj(std::move(o)));
}

// CI #336: trained weights and bias are compared numerically with a
// 1e-9 absolute tolerance instead of by exact string equality of
// their serialized form. The expectations came from the JS oracle;
// another compiler's floating-point arithmetic can differ in the
// last bits (~1e-18 observed on GitHub's g++), which changed the
// serialized text — and failed the check — for values that were
// numerically right. Update counts and labels stay exact.
static const double kTrainedFpTolerance = 1e-9;

static void checkWeightsNear(const Perceptron& p, const char* expWeights,
                             const char* name) {
  g_checks += 1;
  Json expJson = detail::JsonParser(expWeights).parse();
  const Json::Array& exp = expJson.as_array();
  bool ok = exp.size() == 5;
  for (int i = 0; ok && i < 5; ++i) {
    if (std::fabs(p.weights[i] - exp[i].as_number()) > kTrainedFpTolerance)
      ok = false;
  }
  if (ok) return;
  g_failures += 1;
  std::fprintf(stderr, "FAIL %s (%s):\n  expected: %s\n  actual:   %s\n",
               name, "weights", expWeights, weightsJson(p).c_str());
}

static void checkBiasNear(double actual, const char* expBias,
                          const char* name) {
  g_checks += 1;
  double expected = std::strtod(expBias, nullptr);
  if (std::fabs(actual - expected) <= kTrainedFpTolerance) return;
  g_failures += 1;
  std::fprintf(stderr, "FAIL %s (%s):\n  expected: %s\n  actual:   %s\n",
               name, "bias", expBias, analyzeNumToString(actual).c_str());
}

static void checkTrained(const char* name, const Perceptron& p, int updates,
                         const char* expUpdates, const char* expWeights,
                         const char* expBias) {
  checkStrEq(std::to_string(updates), expUpdates, "updates", name);
  checkWeightsNear(p, expWeights, name);
  checkBiasNear(p.bias, expBias, name);
}

// Set A — tests/analyze.test.js's synthetic task: 20 samples, the
// calls feature sweeping 0..1, hot when it exceeds 0.5.
static std::vector<PerceptronTrainSample> samplesA() {
  std::vector<PerceptronTrainSample> samples;
  for (int ii = 0; ii < 20; ++ii) {
    double calls = ii / 19.0;
    PerceptronTrainSample s;
    s.x[0] = calls;
    s.x[1] = 0.1;
    s.x[2] = 0.2;
    s.x[3] = 0;
    s.x[4] = 0.3;
    s.y = calls > 0.5 ? 1 : 0;
    samples.push_back(s);
  }
  return samples;
}

static Perceptron zeroPerceptron() {
  const double zeros[5] = {0, 0, 0, 0, 0};
  return Perceptron::fromWeights(zeros, 0);
}

int main() {
  // A, explicit arguments — the JS test's exact calls: it learns,
  // classifies all 20 samples correctly afterwards, a second pass
  // updates nothing, and a twin trained the same way lands on the
  // same weights (determinism).
  {
    std::vector<PerceptronTrainSample> samples = samplesA();
    Perceptron p = zeroPerceptron();
    int updates = p.train(samples, 100, 0.1);
    checkTrained("train-a-explicit", p, updates,
                 kTrainAUpdates, kTrainAWeights, kTrainABias);
    int correct = 0;
    for (const PerceptronTrainSample& s : samples) {
      int pred = p.predictArray(s.x).label == "hot" ? 1 : 0;
      if (pred == s.y) correct += 1;
    }
    checkStrEq(std::to_string(correct), kTrainACorrectAfter,
               "correct after training", "train-a-explicit");
    checkStrEq(std::to_string(p.train(samples, 100, 0.1)),
               kTrainARetrainUpdates, "retrain updates", "train-a-explicit");
    Perceptron q = zeroPerceptron();
    q.train(samples, 100, 0.1);
    checkStrEq(weightsJson(q), weightsJson(p), "twin weights", "train-a-determinism");
    checkStrEq(analyzeNumToString(q.bias), analyzeNumToString(p.bias),
               "twin bias", "train-a-determinism");
  }

  // A, default arguments (epochs 100, learning rate 0.1 omitted).
  {
    Perceptron p = zeroPerceptron();
    int updates = p.train(samplesA());
    checkTrained("train-a-defaults", p, updates,
                 kTrainADefaultsUpdates, kTrainADefaultsWeights,
                 kTrainADefaultsBias);
  }

  // A, a single epoch: partial progress, no early stop needed.
  {
    Perceptron p = zeroPerceptron();
    int updates = p.train(samplesA(), 1, 0.1);
    checkTrained("train-a-epoch1", p, updates,
                 kTrainAEpoch1Updates, kTrainAEpoch1Weights, kTrainAEpoch1Bias);
  }

  // B — object-form samples through featuresToArray, zero start.
  {
    std::vector<PerceptronTrainSample> samples;
    const struct { NeuronFeatures f; int y; } defs[] = {
        {{0.9, 0.2, 0.1, 0, 0.4}, 1},
        {{0.05, 0, 0, 0, 0.02}, 0},
        {{0.7, 0.5, 0.3, 0.2, 0.5}, 1},
        {{0.2, 0.1, 0, 0, 0.1}, 0},
    };
    for (const auto& d : defs) samples.push_back(trainSampleFromFeatures(d.f, d.y));
    Perceptron p = zeroPerceptron();
    int updates = p.train(samples, 100, 0.1);
    checkTrained("train-b-object", p, updates,
                 kTrainBObjectUpdates, kTrainBObjectWeights, kTrainBObjectBias);
  }

  // C — contradictory labels on identical features: no epoch is
  // error-free, so train runs all 5 epochs.
  {
    std::vector<PerceptronTrainSample> samples;
    for (int y = 1; y >= 0; --y) {
      PerceptronTrainSample s;
      for (int i = 0; i < 5; ++i) s.x[i] = 0.5;
      s.y = y;
      samples.push_back(s);
    }
    Perceptron p = zeroPerceptron();
    int updates = p.train(samples, 5, 0.1);
    checkTrained("train-c-nonconverge", p, updates,
                 kTrainCNonconvergeUpdates, kTrainCNonconvergeWeights,
                 kTrainCNonconvergeBias);
  }

  // Predict edge (src/neurons.js's own comment): bias -0.00001 with
  // zero weights and zero features — the raw score rounds to -0 and
  // still reads "hot".
  {
    const double zeros[5] = {0, 0, 0, 0, 0};
    Perceptron p = Perceptron::fromWeights(zeros, -0.00001);
    checkStrEq(predictJson(p.predictArray(zeros)), kEdgePredict,
               "predict", "predict-edge-rounding");
  }

  // Predict with object features, on the features of the known
  // trace from tests/analyze.test.js, with the default model.
  {
    Json feats = detail::JsonParser(kKnownFeatures).parse();
    NeuronFeatures f;
    f.calls = feats["calls"].as_number();
    f.depth = feats["depth"].as_number();
    f.repeat = feats["repeat"].as_number();
    f.imbalance = feats["imbalance"].as_number();
    f.mix = feats["mix"].as_number();
    Perceptron p = Perceptron::defaultModel();
    checkStrEq(predictJson(p.predictFeatures(f)), kKnownPredict,
               "predict", "predict-known-features");
  }

  std::printf("test_neurons: %d checks, %d failures\n", g_checks, g_failures);
  if (g_failures == 0) {
    std::printf("test_neurons: all checks passed\n");
    return 0;
  }
  return 1;
}
