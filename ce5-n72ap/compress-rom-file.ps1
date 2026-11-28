param(
    [Parameter(Mandatory = $true)][string]$Codec,
    [Parameter(Mandatory = $true)][string]$Source,
    [Parameter(Mandatory = $true)][string]$Destination
)

$ErrorActionPreference = 'Stop'
$codecPath = (Resolve-Path -LiteralPath $Codec).ProviderPath.Replace('"', '""')
Add-Type -TypeDefinition @"
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;

public static class CeRomCompression
{
    [DllImport(@"$codecPath", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint CECompress(byte[] input, uint inputSize, [Out] byte[] output,
                                          uint outputSize, ushort step, uint pageSize);

    [DllImport(@"$codecPath", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint CEDecompress(byte[] input, uint inputSize, [Out] byte[] output,
                                            uint outputSize, uint skip, ushort step, uint pageSize);

    public static void Compress(string source, string destination)
    {
        const uint pageSize = 4096;
        byte[] input = File.ReadAllBytes(source);
        if (input.Length < 2)
            throw new InvalidDataException("The ROM file is too small to compress.");

        byte[] packed = new byte[input.Length];
        uint size = CECompress(input, (uint)input.Length, packed, (uint)packed.Length - 1, 1, pageSize);
        if (size == 0 || size >= packed.Length)
            throw new InvalidDataException("CECompress could not shrink the ROM file.");

        byte[] verification = new byte[input.Length];
        if (CEDecompress(packed, size, verification, (uint)verification.Length, 0, 1, pageSize)
                != verification.Length || !input.SequenceEqual(verification))
            throw new InvalidDataException("CE compression round trip failed.");

        using (FileStream output = File.Create(destination))
            output.Write(packed, 0, (int)size);
    }
}
"@

[CeRomCompression]::Compress($Source, $Destination)
