# Workarounds e diagnóstico Mali

| Controle | Efeito |
| --- | --- |
| System Vulkan — Mali Optimized | Seleciona o loader Vulkan Android. A identificação ARM usa propriedades Vulkan. |
| Mali Balanced | Perfil existente: saída Android padrão, FXAA, sem MSAA e texturas sem cap. |
| Mali Performance | Perfil manual: 960x540 no Android, cap de textura 1024, MSAA/SSAO/SSR/fog desativados ou reduzidos, distância de sombra próxima e alvo de 60 FPS. |
| Mali Quality | Perfil manual: saída Android padrão, texturas completas, MSAA 2x, AO/sombras de contato baixos e fog quarter-res, alvo de 40 FPS. |
| Mali detailed logs | Habilita detalhes de recursos, extensões, descritores, conversões e cache em `MaliCompat`. Desligado por padrão. |
| BCn decode policy — Auto / Force software | Auto consulta a capacidade real do driver e só decodifica BCn quando necessário. Force software sempre decodifica BC1–BC5 para RGBA, inclusive em drivers que poderiam amostrar BCn; útil para diagnóstico e pode aumentar uso de CPU/memória. |
| Texture size cap / anisotropy / FPS / VSync | Ajustes persistidos pelo app antes de iniciar o jogo; os parâmetros usam as opções reais do renderer. |
| GPU-driven world — Auto / Direct / GPU-driven | Controla `SHIFT_GPU_WORLD`; GPU-driven continua condicionado às features e limites Vulkan disponíveis. |
| Transfer queue — Default / Single queue | Single queue ativa `SHIFT_NO_TRANSFER_QUEUE` para contornar problemas de sincronização/driver em diagnóstico. |
| HDR target — Auto / Legacy | Legacy desativa o attachment HDR compacto com `SHIFT_NO_COMPACT_HDR`. |
| Vulkan validation layers | Solicita validation layers com `SHIFT_VALIDATION`; depende de estarem disponíveis para o processo. |
| Mali texture cache | Permite comparar o mesmo caminho de conversão com e sem cache em disco. |
| `SHIFT_GPU_WORLD=0` ou `1` | Compara o caminho de desenho direto com a opção GPU-driven existente, sujeita às features e limites do driver. |
| `SHIFT_NO_TRANSFER_QUEUE=1` | Usa uma única fila para diagnóstico. |
| `SHIFT_NO_COMPACT_HDR=1` | Compara o formato HDR de cena original com o formato compacto existente. |
| `SHIFT_VALIDATION=1` | Solicita validation layers quando estão disponíveis para o processo. |
| Vulkan device feature gating | `shaderDemoteToHelperInvocation` fica desabilitada porque os shaders atuais não a usam; features opcionais só podem ser habilitadas após consulta ao driver. |

O fallback de formato é necessário quando o hardware rejeita o formato de origem. O reparo de sincronização se aplica a qualquer driver. Nenhum preset é selecionado automaticamente. Os tipos BC1–BC5 continuam determinados pelos assets; o controle do launcher escolhe somente Auto ou decodificação forçada para RGBA, nunca muda o codec nem falsifica suporte Vulkan; reduzir texture size cap afeta dimensão/memória, não muda o codec de origem. ASTC/ETC2, BC6H/BC7, compactação de BC4/5 em R8/RG8 e NEON ficam pendentes de corpus ou medição. O hardware aceita R8/RG8 e ASTC/ETC2 no probe. Essa capacidade, sozinha, não estabelece ganho nem fidelidade.

O decoder usa o pipeline existente de Xenos para variantes como CTX1 e DXT3A. DXT3A já passa por transcodificação BC4 no caminho de extração, com a aproximação original. XPR2 mantém o caminho de decodificação, prefilter e RGBA16F existente.

## Painel Android de compatibilidade Vulkan

A aba Settings mostra um probe sob demanda do loader Vulkan do sistema Android: GPU, vendor/device ID, API, driver/driver ID, features Vulkan 1.2 de descriptor indexing quando disponíveis, extensões anunciadas e formatos que aceitam amostragem e transferência para imagem ótima. O probe não altera a seleção de driver nem ativa features; consulta o driver original do sistema independentemente do renderer escolhido. `Refresh probe` repete a leitura. `Share report` abre o seletor de compartilhamento do Android e só inclui dados do dispositivo, configuração gráfica/compatibilidade e resultado Vulkan; nenhum dado é enviado automaticamente. `Reset compatibility overrides to Auto` limpa somente os overrides de BCn, renderer de mundo, fila de transferência, alvo HDR, validation layers e DRS, preservando preset, driver, textura, anisotropia e demais configurações.

## Resolução adaptativa automática em Mali

O código do renderer ativa o DRS para `vendorID=0x13B5` no Android sem mudar o preset escolhido. Sobrecarga usa janela curta e passos maiores até 65% de escala; quando há margem, a escala retorna em passos pequenos. `SHIFT_DRS=0` desativa o ajuste durante diagnóstico. O efeito em FPS e frametime precisa de medição no aparelho, e a escala reduzida pode diminuir nitidez em cenas pesadas.

## Culling do mundo

O caminho direto também reutiliza, dentro de cada passe, a distância ao AABB já calculada para LOD, ordenação e seleção de iluminação/VRS. O cache é temporário por passe e não altera a imagem.

Em GPUs ARM (`vendorID=0x13B5`), o app tenta usar o culling GPU-driven existente, após consultar e exigir cada feature Vulkan. Se o driver não cumprir os requisitos, usa o renderer direto automaticamente. Use `SHIFT_GPU_WORLD=0` apenas para comparar com o caminho direto.

Neste SM-A075M/r54p1, `multiDrawIndirect` e `drawIndirectCount` são falsos, então o caminho GPU-driven permanece desligado. O renderer usa culling espacial conservador no caminho direto; não habilite `SHIFT_GPU_WORLD=1` nesse dispositivo, pois o driver não oferece multi-draw indirect.


## FH2 e memória no Mali

O limite de textura do preset agora é aplicado ao mundo FH2 usando os mips existentes: não reamostra os assets nem altera o formato/canais; a imagem parte do primeiro mip que cabe no limite. `Mali Balanced` usa 1024 px e 540p com DRS, reduz SSAO/contact shadows e usa sombras 1024/duas cascatas quando a seleção não exige alta qualidade. Opções gráficas explicitamente fornecidas continuam prevalecendo. Aumentar o tamanho de célula para 512 m reduz o volume de comandos de draw; o custo de culling e o resultado no aparelho precisam ser medidos.

Menus FH2 convertem toque em clique SDL, enquanto o HUD de direção mantém seu caminho multitouch. Logs `MaliCompat` reportam FPS real em janelas de dois segundos, CPU/GPU frame time, resolução interna, chunks e memória estimada das imagens de mundo.


## Android surface lifecycle — r54p1

Um SIGSEGV monitorado ocorreu em `vkCreateAndroidSurfaceKHR` enquanto o loader Android fazia `android::RefBase::incStrong` em um window pointer nulo/inválido durante recriação de superfície. O código agora delega a criação inicial e a recriação à API SDL3 `SDL_Vulkan_CreateSurface`, que é responsável pelo ciclo de vida da `ANativeWindow`. Build e teste de pausa/retorno ainda pendentes; até lá, a causa é provável, não confirmada.
