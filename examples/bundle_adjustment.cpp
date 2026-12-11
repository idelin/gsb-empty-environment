#include "sparse_ba/sparse_ba.hpp"

#include <cmath>
#include <iostream>
#include <random>
#include <vector>

int main() {
    constexpr int camera_count = 120;
    constexpr int point_count = 300;
    constexpr int observations_per_point = 10;

    std::mt19937_64 random(42);
    std::uniform_real_distribution<double> point_distribution(-5.0, 5.0);
    std::uniform_real_distribution<double> camera_distribution(-1.0, 1.0);
    std::normal_distribution<double> noise(0.0, 0.01);

    std::vector<std::vector<double>> points(
        point_count, std::vector<double>(3));
    std::vector<std::vector<double>> cameras(
        camera_count, std::vector<double>(6));
    for (auto& point : points) {
        for (double& value : point) {
            value = point_distribution(random);
        }
    }
    for (auto& camera : cameras) {
        for (double& value : camera) {
            value = camera_distribution(random);
        }
    }

    struct Observation {
        int camera;
        int point;
        double u;
        double v;
    };
    std::vector<Observation> observations;
    observations.reserve(static_cast<std::size_t>(point_count) *
                         observations_per_point);
    for (int point = 0; point < point_count; ++point) {
        for (int k = 0; k < observations_per_point; ++k) {
            const int camera =
                static_cast<int>((point * 37 + k * 53) % camera_count);
            const auto& c = cameras[static_cast<std::size_t>(camera)];
            const auto& p = points[static_cast<std::size_t>(point)];
            const double depth = 8.0 + c[0] * p[0] + c[1] * p[1] + c[2] * p[2];
            observations.push_back(
                {camera, point,
                 640.0 + 300.0 * (c[3] + p[0]) / depth + noise(random),
                 480.0 + 300.0 * (c[4] + p[1]) / depth + noise(random)});
        }
    }

    sparse_ba::Problem problem;
    problem.parameter_block_sizes.assign(static_cast<std::size_t>(camera_count), 6);
    problem.parameter_block_sizes.insert(problem.parameter_block_sizes.end(),
                                         static_cast<std::size_t>(point_count), 3);
    const auto block_offset = [&](int camera, int point) {
        return static_cast<int>(camera_count) + point;
    };
    for (const Observation& observation : observations) {
        const int camera_block = observation.camera;
        const int point_block = block_offset(observation.camera, observation.point);
        problem.residual_blocks.emplace_back(
            2, std::vector<int>{camera_block, point_block},
            [observation, &cameras, &points](std::span<const double> x,
                                             std::span<double> residual,
                                             std::span<double> jacobian) {
                const double* c = x.data() + observation.camera * 6;
                const double* p =
                    x.data() + camera_count * 6 + observation.point * 3;
                const double depth = 8.0 + c[0] * p[0] + c[1] * p[1] +
                                     c[2] * p[2];
                const double u = 640.0 + 300.0 * (c[3] + p[0]) / depth;
                const double v = 480.0 + 300.0 * (c[4] + p[1]) / depth;
                residual[0] = u - observation.u;
                residual[1] = v - observation.v;

                const double inv = 1.0 / depth;
                const double inv2 = inv * inv;
                const double du_dd = -300.0 * (c[3] + p[0]) * inv2;
                const double dv_dd = -300.0 * (c[4] + p[1]) * inv2;
                // Row-major 2 x 9 block: camera a,b,c,u,v,w then point X,Y,Z.
                jacobian[0] = du_dd * p[0];
                jacobian[1] = du_dd * p[1];
                jacobian[2] = du_dd * p[2];
                jacobian[3] = 300.0 * inv;
                jacobian[4] = 0.0;
                jacobian[5] = 0.0;
                jacobian[6] = du_dd * c[0] + 300.0 * inv;
                jacobian[7] = du_dd * c[1];
                jacobian[8] = du_dd * c[2];
                jacobian[9] = dv_dd * p[0];
                jacobian[10] = dv_dd * p[1];
                jacobian[11] = dv_dd * p[2];
                jacobian[12] = 0.0;
                jacobian[13] = 300.0 * inv;
                jacobian[14] = 0.0;
                jacobian[15] = dv_dd * c[0];
                jacobian[16] = dv_dd * c[1] + 300.0 * inv;
                jacobian[17] = dv_dd * c[2];
            });
    }

    std::vector<double> initial(static_cast<std::size_t>(camera_count * 6 +
                                                         point_count * 3));
    for (int i = 0; i < camera_count * 6; ++i) {
        initial[static_cast<std::size_t>(i)] =
            cameras[static_cast<std::size_t>(i / 6)][static_cast<std::size_t>(i % 6)];
    }
    for (int i = 0; i < point_count * 3; ++i) {
        initial[static_cast<std::size_t>(camera_count * 6 + i)] =
            points[static_cast<std::size_t>(i / 3)][static_cast<std::size_t>(i % 3)];
    }

    sparse_ba::Options options;
    options.robust_kernel = sparse_ba::RobustKernel::Huber;
    options.robust_threshold = 1.0;
    options.gradient_tolerance = 5e-11;
    const auto result = sparse_ba::optimize(problem, initial, options);

    std::cout << "status=" << static_cast<int>(result.status)
              << " iterations=" << result.iterations
              << " accepted=" << result.accepted_steps
              << " objective=" << result.objective
              << " gradient_inf=" << result.gradient_inf_norm
              << " scaled_gradient_inf=" << result.relative_gradient_norm
              << " message=" << result.message << '\n';
    return result.converged() ? 0 : 1;
}

