static const float M_FLOAT_EPS = 1e-8;

// MaterialX geometry nodes use this hook to transform Ruzino's matrices.
float4 mx_matrix_mul(float4x4 matrix, float4 vector)
{
    return mul(matrix, vector);
}

float mx_square(float x)
{
    return x*x;
}

float2 mx_square(float2 x)
{
    return x*x;
}

float3 mx_square(float3 x)
{
    return x*x;
}

