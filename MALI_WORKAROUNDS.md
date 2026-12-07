# Workarounds e diagnóstico Mali

| Controle | Efeito |
| --- | --- |
| System Vulkan — Mali Optimized | Seleciona o loader Vulkan Android. A identificação ARM usa propriedades Vulkan. |
| Mali Balanced | Perfil existente: saída Android padrão, FXAA, sem MSAA e texturas sem cap. |
| Mali Performance | Perfil manual: 960x540 no Android, cap de textura 1024, MSAA/SSAO/SSR/fog desativados ou reduzidos, distância de sombra próxima e alvo de 60 FPS. |
| Mali Quality | Perfil manual: saída Android padrão, texturas completas, MSAA 2x, AO/sombras de contato baixos e fog quarter-res, alvo de 40 FPS. |
| Mali detailed logs | Habilita detalhes de recursos, extensões, descritores, conversões e cache em `MaliCompat`. Desligado por padrão. |
| Mali texture cache | Permite comparar o mesmo caminho de conversão com e sem cache em disco. |
| `SHIFT_GPU_WORLD=0` ou `1` | Compara o caminho de desenho direto com a opção GPU-driven existente, sujeita às features e limites do driver. |
| `SHIFT_NO_TRANSFER_QUEUE=1` | Usa uma única fila para diagnóstico. |
| `SHIFT_NO_COMPACT_HDR=1` | Compara o formato HDR de cena original com o formato compacto existente. |
| `SHIFT_VALIDATION=1` | Solicita validation layers quando estão disponíveis para o processo. |
| Vulkan device feature gating | `shaderDemoteToHelperInvocation` fica desabilitada porque os shaders atuais não a usam; features opcionais só podem ser habilitadas após consulta ao driver. |

O fallback de formato é necessário quando o hardware rejeita o formato de origem. O reparo de sincronização se aplica a qualquer driver. Nenhum preset é selecionado automaticamente. BCn não oferece seletor de codec: o motor usa o formato nativo quando suportado e o fallback RGBA quando necessário; reduzir texture size cap afeta dimensão/memória, não muda o codec de origem. ASTC/ETC2, BC6H/BC7, compactação de BC4/5 em R8/RG8 e NEON ficam pendentes de corpus ou medição. O hardware aceita R8/RG8 e ASTC/ETC2 no probe. Essa capacidade, sozinha, não estabelece ganho nem fidelidade.

O decoder usa o pipeline existente de Xenos para variantes como CTX1 e DXT3A. DXT3A já passa por transcodificação BC4 no caminho de extração, com a aproximação original. XPR2 mantém o caminho de decodificação, prefilter e RGBA16F existente.
