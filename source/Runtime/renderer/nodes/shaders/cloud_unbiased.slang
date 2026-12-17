// Keep exponential steps strictly positive even for a zero RNG draw.
float cloudFlight(float u, float rate)
{
    return -log(max(1.0 - max(u, 1e-7), 1e-9)) / rate;
}

// Sample a direction with pdf Henyey-Greenstein(cosTheta, g) around `dir`.
// Closed-form inverse CDF; the returned pdf exactly matches the HG phase, so
// a phase-sampled path continuation carries weight 1 (albedo 1 medium).
float3 cloudSampleHG(float3 dir, float g, float u1, float u2)
{
    float cost;
    if (abs(g) < 1e-4) {
        cost = 1.0 - 2.0 * u1;
    } else {
        float a = (1.0 - g * g) / (1.0 - g + 2.0 * g * u1);
        cost = (1.0 + g * g - a * a) / (2.0 * g);
    }
    float sint = sqrt(max(1.0 - cost * cost, 0.0));
    float phi = 2.0 * 3.14159265358979 * u2;
    float sinp = sin(phi), cosp = cos(phi);

    // Orthonormal basis around dir.
    float3 up = abs(dir.y) < 0.999 ? float3(0, 1, 0) : float3(1, 0, 0);
    float3 tangent = normalize(cross(up, dir));
    float3 bitangent = cross(dir, tangent);
    return normalize(dir * cost + tangent * (sint * cosp)
                     + bitangent * (sint * sinp));
}
