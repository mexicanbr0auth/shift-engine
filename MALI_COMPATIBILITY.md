# Vulkan nativo ARM Mali

Base upstream `8f71c68dae925f8816ffc3bda17745c6673e2d34`, mantida com o histórico e a licença GPL-3.0-or-later. O fork usa `origin = mexicanbr0auth/shift-engine` e `upstream = arcanite24/shift-engine`.

## Requisito mínimo Vulkan

O renderer Vulkan atual exige que o driver exponha **Vulkan 1.3**, `dynamicRendering` e `synchronization2`. O número da versão de Android e o modelo Mali não garantem esses recursos: a decisão é feita pelas propriedades/features reportadas pelo driver do aparelho. Vulkan 1.2 ou inferior ainda não é suportado por este renderer.

Uma auditoria de inicialização encontrou `shaderDemoteToHelperInvocation` sendo habilitada sem consultar suporte. Essa feature é opcional; os shaders prebuilt atuais não a requerem (alpha test usa `OpKill`). Ela agora permanece desabilitada. Isso evita rejeição de `vkCreateDevice` por drivers que não oferecem demote, sem alterar o comportamento visual dos shaders.

## Diagnóstico do primeiro relato externo

O primeiro relatório recebido, de um Infinix X6853 com Mali-G57 MC2, mostra Vulkan `1.1.177`. O renderer atual rejeita GPUs abaixo de Vulkan 1.3 antes de criar o device e exige `dynamicRendering` e `synchronization2`; essas extensões não aparecem na lista enviada. Portanto, a causa imediata mais provável de não abrir é incompatibilidade com o requisito mínimo do renderer, e não a ausência de BCn: o relatório mostra BC ausente, mas ETC2/ASTC/RGBA8 disponíveis e já existe fallback de BCn. Para suportar esse driver será necessário um backend legado que substitua dynamic rendering e synchronization2 pelo caminho Vulkan 1.1, cobrindo renderer e RHI; não é seguro falsificar a versão nem habilitar features inexistentes. O painel de diagnóstico agora informa esse requisito. Em Vulkan 1.1 também consulta descriptor indexing e driver properties por suas extensões, e marca valores como `not queried` quando a consulta não foi possível em vez de declarar suporte ausente. Ainda falta o log do erro de inicialização para confirmar se houve uma segunda falha além do filtro da API.

## Caminho gráfico

- O Android carrega o Vulkan do sistema. A preferência **System Vulkan — Mali Optimized** seleciona esse loader e exibe as propriedades da GPU e do driver no launcher. A verificação prévia impede que uma configuração Turnip antiga seja aplicada à GPU ARM. O renderer identifica o driver proprietário com `vendorID=0x13b5` e `VK_DRIVER_ID_ARM_PROPRIETARY`, registra `deviceID` e `driverVersion`, e consulta as capacidades selecionadas.
- `renderer_device.cpp` cria instância, seleciona a GPU e a fila com apresentação e habilita as features Vulkan. `libs/rhi` fornece abstrações Vulkan e VMA para recursos e passes modernos. O caminho legado de texturas de carview usa Vulkan diretamente, inclusive no streaming FH1.
- `libs/fh1data/src/xds.cpp` interpreta os fetch constants, desserializa o layout Xenos, converte endianness, separa mip tails e extrai blocos lineares. `libs/fh1data/src/world_texture.cpp` localiza payloads BIX, CAFF e bundles. XPR2 usa o decodificador existente para seis faces e seus níveis. `libs/cars/src/texture_mods.cpp` lê DDS de mods. O caminho de mods já entrega RGBA para BC1–BC3.
- O FH1 consulta propriedades de formato e imagem para o par formato/uso, dimensões e níveis. Um formato nativo adequado segue para staging. O fallback reutiliza o decodificador escalar BC1–BC5 para cada mip. BC1–BC3 conservam cor e alpha. BC4/5 são lineares e preservam os componentes de dados. O image view conserva o swizzle, incluindo seletores zero e um. O fallback mantém a seleção existente de mip levels e usa RGBA8 UNORM ou SRGB.
- O caminho multi-título substituía toda textura BC sem suporte por cinza 1×1. Ele agora decodifica os mips existentes. Havia também uma barreira pós-cópia construída localmente, mas omitida do `VkDependencyInfo` enviado ao driver para RGBA, texturas de mundo e cubemaps. A correção usa o layout de leitura do shader e ignora os índices de família porque as filas compartilham a mesma família. Uploads em segunda fila sinalizam um semáforo que a fila gráfica aguarda.
- Em `world_gpu.cpp`, o split-bindless usa imagens amostradas e sampler em bindings distintos, com limites e flags consultados em `renderer_device.cpp`. O pipeline convencional já é o padrão Android. O teste de SPIR-V encontrou `NonUniform` e `RuntimeDescriptorArray` em `world_gpu.frag.spv`. O valor falso de `shaderSampledImageArrayNonUniformIndexingNative` descreve o modo de implementação. A feature de indexação correspondente é verdadeira no G57.
- O cache de conversão do showroom FH1 usa `NativeCache` separado no cache privado do app. A chave inclui versão do decoder, formato, mip chain, espaço de cor, swizzle e hash dos blocos após detiling/mod. O envelope reaproveita checksums, substituição atômica e eviction do projeto. O limite é 256 MiB, com entradas de até 16 MiB. **Clear Mali texture cache** remove apenas essas entradas. O caminho multi-título faz conversão em memória.

Referências [Khronos — formatos Vulkan](https://docs.vulkan.org/spec/latest/chapters/formats.html), [Khronos — propriedades de descriptor indexing](https://docs.vulkan.org/refpages/latest/refpages/source/VkPhysicalDeviceDescriptorIndexingProperties.html) e [Arm — análise de GPU](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/accelerating-mali-gpu-analysis-using-arm-mobile-studio).

## CI, distribuição e upstream

O workflow **Android ARM64 APK** compila a branch em Ubuntu 24.04, roda testes sintéticos, usa o empacotador oficial e entrega APKs arm64-v8a, SHA-256 e relatórios. As chaves de cache incluem a versão do toolchain ou sistema e a configuração das dependências. CCache valida os próprios objetos. O workflow oficial de Release chama esse mesmo workflow quando um tag estável `v*` é enviado. Crie a tag após revisar os testes e validar a renderização em hardware. Os secrets `SHIFT_ANDROID_KEYSTORE_B64` e `SHIFT_ANDROID_KEYSTORE_PASSWORD` mantêm a assinatura entre builds. Uma execução manual do workflow **Release** com `android-only=true` e `release-tag=vX.Y.Z` publica só o pacote Android quando runners desktop não estão disponíveis.

O APK `shift-drive-arm64.apk` usa o ID oficial. O APK `shift-drive-mali-side-by-side.apk` usa `net.shiftengine.drive.mali` para instalação paralela e seu próprio armazenamento. Use a variante paralela se o certificado da instalação atual for diferente. Configure nela a sua cópia local do jogo via fluxo oficial de setup.

Para sincronizar o fork, mantenha `main` como espelho revisado e integre upstream na branch de desenvolvimento por merge. Sem push forçado.

```sh
git fetch upstream --prune
git switch main
git merge --ff-only upstream/main
git push origin main
git switch feature/mali-native-compat
git merge upstream/main
python3 tools/check-provenance.py
git push origin feature/mali-native-compat
```

## Relato de crash ao iniciar a primeira corrida (4 GB RAM)

O usuário relata que o FH2 funciona no free roam e fecha ao iniciar a primeira corrida. Memória baixa é uma hipótese plausível, mas ainda não confirmada por `logcat`/OOM. Na troca de hub, `reload_world_or_hub` já aguardava a GPU ficar ociosa, mas `upload_world` mantinha buffers, imagens e descritores do mundo anterior em destruição adiada enquanto enviava o mundo novo. A transição agora libera esses recursos antigos após o `wait_idle`, valida o resultado do upload e cancela a largada se a troca de mundo falhar. Isso reduz o pico de memória gráfica; não elimina a sobreposição temporária dos dados CPU dos dois backends de mundo. A confirmação depende de build e teste no aparelho, incluindo captura de `logcat` para identificar OOM do Android, erro de alocação Vulkan ou outra falha.

## Otimização de fluidez no renderer FH1/Mali

No Android, o renderer identifica dispositivos ARM pelo `vendorID=0x13B5`, inclusive drivers antigos com `driverID=0` ou nome genérico. Neles, a resolução interna adaptativa (DRS) é ativada automaticamente sem trocar nem regravar o preset salvo. O controlador reage em janelas de 12 quadros, reduz mais por decisão sob sobrecarga e permite cair até 65% da resolução-alvo; com folga, sobe gradualmente. `SHIFT_DRS=0` continua disponível para diagnóstico. Essa mudança é motivada pelo overlay anterior do usuário, que mostrou a GPU saturada e melhor tempo de quadro ao renderizar a 75%; ainda não há medição após a mudança.

## Culling GPU-driven em Mali

O caminho `WorldGpu` é agora selecionado automaticamente em Android quando `vendorID=0x13B5`. Ele permanece condicionado às features Vulkan reais de descriptor indexing, multi-draw indirect e draw-indirect-count que o caminho exige; se alguma faltar, o renderer mantém o desenho direto sem habilitar feature falsa. Adreno/Turnip e Apple mantêm o comportamento anterior. `SHIFT_GPU_WORLD=0` força o caminho direto para comparar ou diagnosticar. A seleção e as capacidades são registradas localmente com `MaliCompat`.

## Caminho direto Mali sem multi-draw indirect

- O caminho direto agora mantém cache temporário de distância mínima/máxima por AABB durante a gravação de cada passe. Isso reaproveita o cálculo entre rejeição por LOD, ordenação e seleção de iluminação/VRS, sem alterar thresholds ou resultado visual. O buffer é retido entre frames e cresce somente quando a lista de draws cresce.

O relatório SM-A075M/r54p1 mostra `multiDrawIndirect=false`, `drawIndirectCount=false` e `maxDrawIndirectCount=1`. Portanto o `WorldGpu` não pode ser habilitado com segurança nesse driver, mesmo com descriptor indexing disponível; o renderer mantém o caminho direto. Para reduzir custo de culling nesse fallback, os draws válidos agora são agrupados em células espaciais de 64 m com AABBs conservadores; células inteiras fora do frustum são rejeitadas antes dos testes individuais. Os draws dentro das células ainda passam pelo culling original.


## Diagnóstico e correções do FH2 no Mali-G57

Na captura de diagnóstico do SM-A075M com Mali-G57 MC2/r54p1, o driver reportou BC indisponível, ETC2/ASTC disponíveis. O upload de mundo concluiu sem falhas de textura (`869/869` em um hub; `811/811` em outro). Isso comprova que os recursos foram decodificados/enviados, mas não valida o material, UV, cor ou imagem final. A captura de tela recebida era do menu/hub e mostrava o mundo escuro; o defeito visual da corrida ainda precisa ser isolado com captura da mesma cena.

`dumpsys meminfo` durante o menu chegou a aproximadamente 2,7 GiB PSS, dos quais 2,1 GiB estavam contabilizados como Graphics. Isso dá uma causa concreta para pressão de memória e pausas; não é prova isolada da causa dos engasgos de áudio. O caminho multi-game não aplicava `TextureCap` aos mips do mundo. Agora o upload FH2 começa pelo mip correspondente ao limite configurado, mantém formato, canais, alpha, sRGB e os níveis restantes. `Mali Balanced` passa a usar 1024 px/540p, DRS e efeitos de SSAO/contact shadow desligados por padrão; sombras padrão/baixas usam mapa 1024 com duas cascatas. Configurações explícitas continuam prevalecendo. As células de batches Mali passam de 256 m para 512 m para reduzir comandos Vulkan; o culling ainda verifica a caixa de cada célula visível.

Toques em menus FH2 são traduzidos para cliques SDL; toque de pause retoma o HUD. O caminho touchscreen de dirigir no HUD permanece separado. O renderer também escreve FPS real por janela de 2 s, CPU frame time, GPU frame time, resolução interna e número de chunks sob `MaliCompat`, para distinguir lentidão da GPU de contadores de tempo limitados. Ganhos e correção visual aguardam APK novo e repetição da corrida no aparelho.


## FH2: resultado de corrida monitorada e próxima correção

No SM-A075M/Mali-G57 MC2 r54p1, a build `0.3.5` registrou apenas 5,5–7 FPS a 1200×540 (GPU 142–199 ms). Uploads de textura não falharam (869–958 imagens, zero misses; 297–324 MiB estimados), mas isso não prova fidelidade visual. O Vulkan do sistema não oferece `multiDrawIndirect` nem `drawIndirectCount`, então a rota direta é a escolha compatível. A sessão tinha SSAO e contact shadows baixos e DRS desligado por opções explícitas do launcher.

Ao retornar ao app, o log registrou SIGSEGV em `vkCreateAndroidSurfaceKHR`, dentro do loader Android, ao tentar elevar uma referência nula. A correção substitui a criação manual da superfície nativa por `SDL_Vulkan_CreateSurface` tanto na inicialização quanto na recriação; precisa ser compilada e testada em retorno de background. A próxima telemetria separa os tempos dos passes GPU e as esperas/gravação/submissão da CPU. A causa do custo alto e a correção visual seguem abertas até esses dados e uma captura da corrida.
