#pragma once

#include "CoreMinimal.h"
#include "Math/RandomStream.h"

/**
 * FMathUtilities
 * 
 * Static math utility functions for sensor simulation.
 */
class REALISTICSENSORS_API FMathUtilities
{
public:
    /**
     * Sample from a Gaussian (Normal) distribution using Box-Muller transform.
     * 
     * @param Mean      Mean of the distribution
     * @param Sigma     Standard deviation (if <= 0, returns Mean deterministically)
     * @param RNG       Random stream for sampling
     * @return          Sample from N(Mean, Sigma^2)
     */
    static float SampleGaussian(float Mean, float Sigma, FRandomStream& RNG);

    /**
     * Sample from an Inverse Gaussian (Wald) distribution.
     * 
     * The Inverse Gaussian models first-passage time for Brownian motion with drift,
     * useful for realistic DVS event timestamp simulation.
     * 
     * Uses the Michael/Schucany/Haas algorithm.
     * 
     * @param Mu        Mean of the distribution (must be > 0)
     * @param Sigma     Standard deviation (if <= 0, returns Mu deterministically)
     * @param RNG       Random stream for sampling
     * @return          Sample from IG(Mu, Lambda) where Lambda = Mu^3/Sigma^2
     */
    static float SampleInverseGaussian(float Mu, float Sigma, FRandomStream& RNG);
};
