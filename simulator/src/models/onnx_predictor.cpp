#include "models/onnx_predictor.h"
#include "utils/logger.h"
#include "utils/error.h"
#include <cstring>

ONNXPredictor::ONNXPredictor() {
    env_ = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "FireSimulator");
    session_options_ = std::make_unique<Ort::SessionOptions>();
    session_options_->SetIntraOpNumThreads(1);
}

ONNXPredictor::~ONNXPredictor() {
    // Clean up allocated strings
    for (const char* name : input_names_) {
        delete[] name;
    }
    for (const char* name : output_names_) {
        delete[] name;
    }
}

void ONNXPredictor::loadModel(const std::string& model_path, size_t expectedInputs) {
    try {
        session_ = std::make_unique<Ort::Session>(*env_, model_path.c_str(), *session_options_);
    } catch (const std::exception& e) {
        throw InputError("cannot load ONNX model " + model_path + ": " + e.what());
    }
    if (session_->GetInputCount() < 1 || session_->GetOutputCount() < 1) {
        throw InputError("ONNX model " + model_path + " has no input or no output");
    }

    Ort::AllocatorWithDefaultOptions allocator;
    auto input_name = session_->GetInputNameAllocated(0, allocator);
    char* input_name_copy = new char[std::strlen(input_name.get()) + 1];
    std::strcpy(input_name_copy, input_name.get());
    input_names_.push_back(input_name_copy);
    auto output_name = session_->GetOutputNameAllocated(0, allocator);
    char* output_name_copy = new char[std::strlen(output_name.get()) + 1];
    std::strcpy(output_name_copy, output_name.get());
    output_names_.push_back(output_name_copy);

    // The shape info is a view into its TypeInfo, so each TypeInfo must outlive it.
    Ort::TypeInfo input_type = session_->GetInputTypeInfo(0);
    auto input_info = input_type.GetTensorTypeAndShapeInfo();
    input_dims_ = input_info.GetShape();
    if (input_info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || input_dims_.size() != 2) {
        throw InputError("ONNX model " + model_path + ": input 0 must be a 2-D float tensor");
    }
    if (input_dims_[1] > 0 && static_cast<size_t>(input_dims_[1]) != expectedInputs) {
        throw InputError("ONNX model " + model_path + " takes " + std::to_string(input_dims_[1]) +
                         " features, the feature config lists " + std::to_string(expectedInputs));
    }
    Ort::TypeInfo output_type = session_->GetOutputTypeInfo(0);
    auto output_info = output_type.GetTensorTypeAndShapeInfo();
    std::vector<int64_t> output_dims = output_info.GetShape();
    bool onePerRow = output_dims.size() == 1 || (output_dims.size() == 2 && output_dims[1] == 1);
    if (output_info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || !onePerRow) {
        throw InputError("ONNX model " + model_path + ": output 0 must be one float per row");
    }
    LOG_INFO("Loaded ONNX model {} ({} inputs)", model_path, expectedInputs);
}

float ONNXPredictor::predict(const std::vector<float>& features) {
    try {
        std::vector<int64_t> input_shape = {1, static_cast<int64_t>(features.size())};
        auto memory_info = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value input_tensor = Ort::Value::CreateTensor<float>(
            memory_info, const_cast<float*>(features.data()), features.size(), input_shape.data(), input_shape.size());
        auto output_tensors = session_->Run(Ort::RunOptions{nullptr}, input_names_.data(), &input_tensor, 1,
                                            output_names_.data(), 1);
        if (output_tensors.size() != 1 || output_tensors[0].GetTensorTypeAndShapeInfo().GetElementCount() != 1) {
            throw std::runtime_error("expected one output value");
        }
        return output_tensors[0].GetTensorMutableData<float>()[0];
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("ONNX prediction failed: ") + e.what());
    }
}
