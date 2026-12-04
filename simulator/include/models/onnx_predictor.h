// include/models/onnx_predictor.h
#ifndef ONNX_PREDICTOR_H
#define ONNX_PREDICTOR_H

#include <onnxruntime/onnxruntime_cxx_api.h>
#include <vector>
#include <string>
#include <memory>
#include <cstdint>

class ONNXPredictor {
public:
    ONNXPredictor();
    ~ONNXPredictor();
    
    // Loads the model and checks it takes one float row of expectedInputs values (when the width is fixed)
    // and returns one float per row. Throws InputError naming the path.
    void loadModel(const std::string& model_path, size_t expectedInputs);
    // Runs one row through the model. Throws std::runtime_error when inference fails.
    float predict(const std::vector<float>& features);
    
private:
    std::unique_ptr<Ort::Env> env_;
    std::unique_ptr<Ort::Session> session_;
    std::unique_ptr<Ort::SessionOptions> session_options_;
    
    std::vector<const char*> input_names_;
    std::vector<const char*> output_names_;
    std::vector<int64_t> input_dims_;
};

#endif // ONNX_PREDICTOR_H