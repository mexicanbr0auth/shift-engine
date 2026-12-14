# Resultados e roteiro de testes Mali

## Auditoria adicional de compatibilidade

- O renderer carview rejeita dispositivos abaixo de Vulkan 1.3 e exige `dynamicRendering` e `synchronization2`. Portanto, a compatibilidade de Mali-G52/G57 depende do driver/vendor Android instalado, não somente do nome da GPU.
- Corrigida a habilitação incondicional da feature opcional `shaderDemoteToHelperInvocation`. Os SPIR-V atuais não contêm `DemoteToHelperInvocation`; o caminho de alpha test permanece com `OpKill`.
- Ainda não recebemos logcat dos relatos de crash em G52/G57, então não é possível atribuir esses relatos a essa falha específica.

## Executados no SM-A075M

- Android API 37, Mali-G57 MC2, `vendorID=0x13b5`, `deviceID=0x90930010`, `ARM_PROPRIETARY`, driver 54.1.0/r54p1. O probe usa diretamente `/system/lib64/libvulkan.so`.
- `mali_vulkan_probe` passou. BC1–BC7 consultados foram rejeitados. R8, RG8, RGBA8 UNORM/SRGB e RGBA16F aceitam imagens 2D e cube com oito mips, transferência de destino e amostragem linear. Dimensão acima do limite foi rejeitada.
- Os vetores sintéticos novos de BC1–BC5 passaram em ARM64/Termux. Incluem alpha explícito e interpolado, bloco parcial, mip 1×1, truncamento e canais de normal map. `spirv-val --target-env vulkan1.3` passou para 13 shaders de mundo/veículo/culling e `spirv-dis` confirmou as decorations esperadas.
- O relatório de CI inclui JUnit, logs de compilação, cabeçalhos ELF, certificado e SHA-256. A varredura binária em CI cobre padrões, magics e código guest sem corpus retail. O confronto de fingerprints exige uma cópia local autorizada.
- Nas capturas fornecidas pelo usuário (build `cc50a92`), o overlay mostrou: a 100% de escala e MSAA 4×, 31 FPS, GPU 32,94 ms/100%, cena 19,65 ms e sombras 5,99 ms; a 75% de escala, 57 FPS com GPU 16,33 ms/94% e 68 FPS com GPU 14,76 ms/99%. Os três registros mostram uso de GPU no limite; os dois últimos se aproximam do orçamento de 16,67 ms para 60 FPS. São amostras de overlay, não benchmark controlado.
- Foram inspecionados três quadros de um vídeo de gameplay de ~102 s. Carros, estrada, terreno, vegetação, céu e HUD estão visíveis sem texturas claramente ausentes nos quadros examinados. O usuário considera a performance boa.

## Ainda dependem de execução com o jogo no aparelho

Instale a variante paralela e configure o jogo no launcher. O exemplo usa o ID paralelo e recebe resultados em arquivo local. Execute em uma sessão de teste sem salvar progresso.

```sh
adb install -r shift-drive-mali-side-by-side.apk
adb shell 'am start -S -n net.shiftengine.drive.mali/net.shiftengine.drive.SetupActivity --es driver mali-system --es env "SHIFT_MALI_DIAGNOSTICS=1" --es bench_args "--no-save --preset low --bench-scenario noon_cruise --seconds 60 --bench-warmup 10 --bench-json /sdcard/Android/data/net.shiftengine.drive.mali/files/mali-low-noon.json --bench-csv /sdcard/Android/data/net.shiftengine.drive.mali/files/mali-low-noon.csv"'
adb logcat -d -v threadtime -s MaliCompat ShiftEngine Vulkan > mali-logcat.txt
adb pull /sdcard/Android/data/net.shiftengine.drive.mali/files/mali-low-noon.json
adb pull /sdcard/Android/data/net.shiftengine.drive.mali/files/mali-low-noon.csv
adb exec-out screencap -p > mali-frame.png
```

Repita com `midnight_lights`, `cockpit_mirrors`, `race_pack`, `autoshow_studio`, `ui4_heavy` e `cold_boot_switch`. Compare capturas nas mesmas câmeras, com resolução, clima, horário e preset iguais, usando PanVK somente numa instalação de referência independente. No free roam, registre um trecho com água visível e avalie terreno, estradas, vegetação, construções, céu, sombras e interfaces. Use corrida e showroom para veículos, normais, alpha e reflexos. Colete uma sessão prolongada e repita um teste com cache quente e outro após limpar somente o cache de texturas. Retorne JSON/CSV, capturas e logcat. FPS médio, 1% low, frame time, tempo de carregamento, RSS e VMA são registrados pelo benchmark. Nenhum desses números foi inferido a partir do probe.

## DRS automático para Mali no FH1

- Otimização adicional do caminho CPU direto: distâncias mínimas/máximas ao AABB são calculadas uma vez e reutilizadas durante LOD, ordenação e escolha de pipeline. A compilação ARM64 deve confirmar a integração; não há ainda medição de FPS ou tempo de CPU após essa mudança.

- Alterado o renderer para reconhecer ARM por vendorID `0x13B5`, inclusive quando o driver informa `driverID=0`/nome genérico. Em Android, ativa DRS sem substituir o preset salvo; janela de 12 quadros, resposta mais forte sob sobrecarga e piso de 65%. `SHIFT_DRS=0` desativa para diagnóstico.
- Os números antigos do overlay (31 FPS/32,94 ms na escala cheia e 57–68 FPS/14,76–16,33 ms em 75%) são anteriores à mudança e não são resultados desta compilação.
- A alteração ainda aguarda build Android, instalação e medição controlada no SM-A075M. `adb devices -l` não encontrou aparelho conectado nesta sessão.

## Seleção automática do renderer de mundo Mali

- Ativado o caminho GPU-driven existente por padrão em Android ARM (`vendorID=0x13B5`), sem modificar as regras de habilitação de features: drivers sem requisitos completos permanecem no caminho direto. Adreno/Turnip e Apple não mudam. `MaliCompat` registra o caminho e recursos relevantes.
- A melhoria de CPU/draw submission é esperada em cenas grandes, mas não medida ainda no SM-A075M. O APK anterior em que o usuário observou 23 FPS não contém esta otimização. A build desta alteração e validação visual ainda estão pendentes.

## Recurso Vulkan confirmado no SM-A075M/r54p1

- Relatório fornecido pelo usuário: `multiDrawIndirect=false`, `drawIndirectCount=false`, `maxDrawIndirectCount=1`. Assim, apesar de descriptor indexing/runtime array/nonuniform suportados e limites de descriptors amplos, o gate atual do `WorldGpu` corretamente seleciona `direct` nesta GPU. `shaderSampledImageArrayNonUniformIndexingNative=false` não é a causa.
- Adicionado culling espacial por células conservadoras no caminho direto do FH1: evita repetir os quatro testes de frustum em cada draw quando a célula inteira está fora da tela. Não altera os testes individuais das células visíveis. APK e teste visual ainda pendentes; nenhum ganho de FPS foi medido.


## FH2 no Galaxy A07 / Mali-G57 MC2 r54p1 (13-12-2026)

- Relato do usuário: controles do HUD funcionam, mas menu sem toque, jogo percebido a cerca de 3 FPS, contador parado em 20 FPS/50 ms, texturas faltando/degradadas e áudio irregular.
- Monitoramento Android confirmou driver Mali-G57 MC2 r54p1 e vários uploads de mundo sem falha (por exemplo, 869/869 e 811/811). Nenhum upload perdido foi registrado; isso não verifica a imagem final dos materiais. A captura visual coletada foi no menu/hub, não numa corrida estável.
- `dumpsys meminfo` durante essa sessão: total PSS 2,700,212 KiB e categoria Graphics 2,154,288 KiB. Os valores são de uma amostra no menu e podem variar; são uma indicação de pressão de memória, não uma medição de FPS.
- Correções em andamento nesta revisão: aplicar TextureCap aos mips do mundo FH2, preset Mali Balanced mais leve, conversão de toque para menus, batch espacial maior em Mali e telemetria de frame real.
- Build Android desta revisão, frame time/fps da corrida, qualidade visual, estabilidade e áudio: pendentes; ainda não declarar ganho. Repetir captura durante 30 s na mesma corrida após instalar o APK novo.


## FH2 — corrida monitorada no SM-A075M (build 0.3.5 / 8c7cea49)

- CI Android ARM64 e testes sintéticos passaram; APK assinado foi instalado com `adb install -r`.
- Telemetria da engine mostrou 5,5–7,0 FPS sustentados; `frame` ficou em 143–183 ms e `gpu` em 142–199 ms. Houve uma amostra de 1008 ms durante recarga de mundo. A tela renderizava a 1200×540. Isso confirma que o contador do HUD superestimava a taxa real.
- O relatório Vulkan selecionou renderer direto: `multiDrawIndirect=0` e `drawIndirectCount=0`; descriptor indexing/runtime arrays estavam disponíveis. A engine usou a rota compatível com as features reais.
- Uploads foram concluídos: 869/869, 887/887 e 958/958, sempre `misses=0`; estimativa residente de imagens de mundo ficou entre 297 e 324 MiB. Isso não garante que o conteúdo decodificado esteja visualmente correto.
- A configuração efetiva registrada foi `ssao=low`, `contact_shadows=low`, `drs=0`. As opções explícitas vindas do launcher prevaleceram sobre defaults Mali, portanto a build não reduziu esses efeitos nem habilitou DRS nesta sessão.
- Ao recriar a superfície Android, ocorreu SIGSEGV em `vkCreateAndroidSurfaceKHR`/`CreateAndroidSurfaceKHR`, com dereferência nula em `android::RefBase::incStrong`. Correção em andamento: delegar a criação de superfície ao `SDL_Vulkan_CreateSurface` também no Android.
- A medição identifica trabalho alto tanto no GPU quanto no loop principal, mas ainda não isola qual passe domina. Próxima build acrescenta tempos de passes GPU e espera/gravação/submissão para guiar otimização sem remover efeitos às cegas.
- Ainda pendentes: confirmar a estabilidade ao voltar ao app, diagnosticar texturas visualmente erradas e áudio, e repetir FPS após a próxima build. Nenhum ganho de performance foi comprovado até agora.
