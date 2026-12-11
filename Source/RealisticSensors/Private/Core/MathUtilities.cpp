#include "Core/MathUtilities.h"

float FMathUtilities::SampleGaussian(float Mean, float Sigma, FRandomStream& RNG)
{
    if (Sigma <= 0.0f)
    {
        return Mean;
    }

    // Box-Muller transform
    float U1 = FMath::Max(0.0001f, RNG.FRand());
    float U2 = RNG.FRand();
    float Z = FMath::Sqrt(-2.0f * FMath::Loge(U1)) * FMath::Cos(2.0f * PI * U2);

    return Mean + Z * Sigma;
}

float FMathUtilities::SampleInverseGaussian(float Mu, float Sigma, FRandomStream& RNG)
{
    // Early out: if sigma is zero or negative, return deterministic mean
    // This also prevents divide-by-zero in Lambda calculation
    if (Sigma <= 0.0f || Mu <= 0.0f)
    {
        return Mu;
    }

    // Inverse Gaussian parameterization: IG(mu, lambda)
    // where Variance = mu^3/lambda, so lambda = mu^3/sigma^2
    float Lambda = (Mu * Mu * Mu) / (Sigma * Sigma);

    // Sample standard normal using Box-Muller transform
    float U1 = FMath::Max(0.0001f, RNG.FRand());
    float U2 = RNG.FRand();
    float V = FMath::Sqrt(-2.0f * FMath::Loge(U1)) * FMath::Cos(2.0f * PI * U2);

    // Michael/Schucany/Haas algorithm for Inverse Gaussian
    float Y = V * V;
    float X = Mu + (Mu * Mu * Y) / (2.0f * Lambda)
            - (Mu / (2.0f * Lambda)) * FMath::Sqrt(4.0f * Mu * Lambda * Y + Mu * Mu * Y * Y);

    // Accept/reject step
    float U = RNG.FRand();
    if (U <= Mu / (Mu + X))
    {
        return FMath::Max(0.0f, X);
    }

    return FMath::Max(0.0f, (Mu * Mu) / X);
}
