// Oracle-generated expectations for the C++ port of the perceptron's
// train() and the full createPerceptron predict path (port run 7,
// slice 2). Produced by the JS oracle (dist/iroh-node.js) — never
// hand-derived. The sample sets are defined in test_neurons.cpp
// (mirroring tests/analyze.test.js and the generator); only the
// outcomes below are oracle output.

static const char* kTrainAUpdates = "40";
static const char* kTrainAWeights = "[0.4473684210526315,-0.020000000000000004,-0.04000000000000001,0,-0.06]";
static const char* kTrainABias = "-0.2";
static const char* kTrainADefaultsUpdates = "40";
static const char* kTrainADefaultsWeights = "[0.4473684210526315,-0.020000000000000004,-0.04000000000000001,0,-0.06]";
static const char* kTrainADefaultsBias = "-0.2";
static const char* kTrainAEpoch1Updates = "2";
static const char* kTrainAEpoch1Weights = "[0.05263157894736842,0,0,0,0]";
static const char* kTrainAEpoch1Bias = "0";
static const char* kTrainARetrainUpdates = "0";
static const char* kTrainACorrectAfter = "20";
static const char* kTrainBObjectUpdates = "5";
static const char* kTrainBObjectWeights = "[0.13,0.060000000000000005,0.04,0.020000000000000004,0.07600000000000001]";
static const char* kTrainBObjectBias = "-0.1";
static const char* kTrainCNonconvergeUpdates = "9";
static const char* kTrainCNonconvergeWeights = "[-0.05,-0.05,-0.05,-0.05,-0.05]";
static const char* kTrainCNonconvergeBias = "-0.1";
static const char* kEdgePredict = "{\"score\":0,\"label\":\"hot\"}";
static const char* kKnownFeatures = "{\"calls\":0.04,\"depth\":0.1,\"repeat\":0.25,\"imbalance\":0,\"mix\":0.3333333333333333}";
static const char* kKnownPredict = "{\"score\":-0.0434,\"label\":\"normal\"}";
