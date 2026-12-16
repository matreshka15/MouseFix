<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/logo-lockup-dark.png">
    <img src="assets/logo-lockup-light.png" alt="MouseFix" width="360">
  </picture>
</p>

<p align="center">
  Tu ratón no está roto. El que falla es el interruptor.
</p>

<p align="center">
  <a href="https://apps.microsoft.com/detail/9PD5WFXK17TT?cid=readme-es">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="assets/store-badge-en-light.svg">
      <img src="assets/store-badge-en-dark.svg" alt="Consigue MouseFix en Microsoft Store" height="56">
    </picture>
  </a>
</p>

<p align="center"><a href="README.md">English</a> · <a href="README.zh-CN.md">简体中文</a> · <strong>Español</strong> · <a href="README.ru.md">Русский</a></p>

<img src="assets/readme-hero-es.jpg" alt="MouseFix: un clic sigue siendo un clic." width="100%">

## Señales de un ratón desgastado

- Haces clic una vez en un nombre de archivo y entra en modo de cambio de nombre.

- Bajas la página y vuelve a subir sola.

- Arrastras un archivo o seleccionas texto y, a mitad de camino, el botón se suelta.

Estas cosas suelen tener una misma causa. Con los años, los contactos de un interruptor o del codificador de la rueda se oxidan, y una sola pulsación empieza a producir varios rebotes de contacto muy rápidos. Windows lee cada uno como un clic independiente.

Un ratón nuevo lo soluciona para siempre, pero cuesta dinero. Si el tuyo está bien en todo lo demás, MouseFix lo mantiene en marcha: sin desmontar nada y sin soldar.

## Cómo funciona

MouseFix intercepta la entrada del ratón antes de que Windows la vea. El ruido de más se descarta; los clics reales pasan intactos.

No hay nada que configurar después de instalar. Vive en la bandeja del sistema y no estorba.

Los clics del día a día se sienten instantáneos.

La protección de arrastre/pulsación larga es la única excepción. Cuando una pulsación dura más de 200 ms, o cuando sueltas un arrastre, puede tardar 150–165 ms en registrarse; ese retardo es lo que usa MouseFix para distinguir un arrastre o una pulsación larga de un rebote. Viene activada para el botón izquierdo por defecto.

## Instalación

Requiere Windows 10 versión 1809 (build 17763) o posterior, de 64 bits (x64 o ARM64).

| | [Microsoft Store](https://apps.microsoft.com/detail/9PD5WFXK17TT?cid=readme-es) | Compilar desde el código fuente |
| :--- | :--- | :--- |
| Precio | $2.99, con prueba disponible | Gratis |
| Firma | Firmada por Microsoft, SmartScreen no muestra avisos | Sin firma; SmartScreen puede avisar |
| Instalar / quitar | Lo gestiona Windows | La colocas en una carpeta y la borras al terminar |
| Actualizaciones | Automáticas | Recompilar en cada versión |
| Inicio | Activado por defecto; se apaga en `Configuración > Aplicaciones > Aplicaciones de inicio` | No se registra; ejecuta `add_to_startup.ps1` una vez |
| Ideal para | Instalar una vez y olvidarse | Leer el código y usar una compilación propia |

Las dos columnas salen del mismo código, y la versión de Microsoft Store se compila desde este repositorio. Ahora mismo es la 1.0.16; consulta [CHANGELOG.md](CHANGELOG.md) para cambios anteriores.

<details>
<summary>Compilar desde el código fuente</summary>

1. Abre `MouseFix/MouseFix.sln` en Visual Studio 2022.
2. Compila `Release` para `x64` o `ARM64`. MouseFix solo es de 64 bits, así que no hay versión x86; ejecuta `build_release.bat` sin argumentos para compilar las dos arquitecturas.
3. Coloca `add_to_startup.ps1` junto al exe y ejecútalo una vez:
   `powershell -ExecutionPolicy Bypass -File .\add_to_startup.ps1 -Path .\MouseFix-x64.exe`
   Se deshace con `.\add_to_startup.ps1 -Remove`; por defecto crea un acceso directo en la carpeta Inicio, y `-Method Registry` escribe la entrada Run del usuario actual.

La configuración vive en `HKCU\Software\MouseFix`.

</details>

También hay una compilación heredada: v1.0.4 en la página de [Releases](https://github.com/matreshka15/MouseFix/releases/tag/v1.0.4) ([x64](https://github.com/matreshka15/MouseFix/releases/download/v1.0.4/MouseFix-x64.exe), [x86](https://github.com/matreshka15/MouseFix/releases/download/v1.0.4/MouseFix-x86.exe)), ejecutables independientes que descargas y ejecutas.

## Empieza con un preajuste

| Preajuste | Botones | Rueda |
| :--- | ---: | ---: |
| Default (predeterminado) | 50 ms | 30 ms |
| Office (oficina) | 60 ms | 35 ms |
| Strict (estricto) | 40 ms | 20 ms |

Cada ratón envejece a su ritmo, así que el izquierdo, el derecho, el central, X1, X2 y la rueda tienen su propio umbral, ajustable de 1 a 200 ms.

Desde la 1.0.9, la protección de arrastre/pulsación larga (Smart Drag) se puede activar o desactivar por botón. Por defecto solo está activada en el botón izquierdo. Si una herramienta de gestos inicia un programa al soltar un botón, desactiva la protección de arrastre/pulsación larga en ese botón; el retardo al soltar puede impedir que la ventana lanzada pase al primer plano.

Cuando la aplicación en primer plano se ejecuta como administrador, MouseFix deja pasar el soltar del arrastre/pulsación larga. Windows no permite que un proceso de integridad normal inyecte entrada en una ventana de mayor integridad, y retener ese soltar dejaría el botón atascado. El filtrado de clics y rueda sigue funcionando.

<img src="assets/presets.jpg" alt="Ajustes de umbral de MouseFix" width="100%">

Empieza con uno de los tres preajustes. Si los doble clics desaparecen, ya está. Si subes el valor, el filtrado se vuelve más estricto, aunque un doble clic rápido deliberado puede quedar atrapado. Si lo bajas, los clics siguen rápidos, pero puede colarse algo de ruido. Ajusta a partir de ahí si hace falta.

## Solución de problemas

**¿Cómo cierro MouseFix?** Haz clic derecho en el icono de la bandeja y elige Exit. El proceso termina en menos de un segundo, aunque la consulta de licencia de Microsoft Store nunca responda.

**¿Qué pasa cuando termina la prueba?** El filtrado se pausa, y el menú de la bandeja y el mensaje emergente lo indican. Compra la versión completa en Microsoft Store y reinicia MouseFix para recuperar el filtrado.

**Un botón sigue fallando, o quiero probar sin MouseFix.** Abre el menú de la bandeja y elige "Disable all" para parar el filtrado, o desactiva la protección de arrastre/pulsación larga por botón en ese mismo menú. Ambas opciones se recuerdan.

**Los doble clics han vuelto.** Un software de seguridad puede estar bloqueando el hook de ratón de bajo nivel. Comprueba si MouseFix está en cuarentena o bloqueado en silencio, déjalo pasar y vuelve a iniciarlo; MouseFix no pelea por el hook.

**La ventana en primer plano se ejecuta como administrador.** Un proceso de integridad normal no puede inyectar entrada en una ventana de mayor integridad, así que MouseFix deja pasar el soltar del arrastre/pulsación larga. El filtrado de clics y rueda sigue funcionando.

**¿Dónde están los registros?** Las versiones Release no llevan código de registro. Las versiones Debug escriben en la salida del depurador; léela con DebugView o Visual Studio.

**¿Cómo actualizo o desinstalo?** La versión de Microsoft Store se actualiza desde Microsoft Store: Configuración > Aplicaciones > Aplicaciones instaladas > MouseFix > Desinstalar. La versión portable se actualiza cambiando el exe; para desinstalarla, borra el exe, borra `HKCU\Software\MouseFix` y ejecuta `add_to_startup.ps1 -Remove`.

## Apoyar a MouseFix

Si MouseFix te ha dado unos años más con tu ratón, una copia en Microsoft Store es la forma más simple de dar las gracias ❤️

El código sigue abierto de todos modos, y puedes compilarlo tú mismo.

## Idiomas

La interfaz está en inglés y chino simplificado, siguiendo el idioma de Windows. Cualquier otro idioma, incluido el chino tradicional, vuelve al inglés.

## Privacidad

MouseFix no recopila telemetría ni guarda eventos del ratón. La configuración y el contador acumulado de bloqueos se guardan en tu PC. Las estadísticas de la sesión actual viven en memoria y se borran al salir de MouseFix. El menú de la bandeja abre la ventana de estadísticas, que muestra Blocked this session y Cumulative blocked; **Reset session stats** borra solo la sesión actual y conserva el total acumulado. Desde la 1.0.15 el contador acumulado también incluye la protección de arrastre/pulsación larga, así que puede crecer más rápido tras una actualización que antes.

La app lee la licencia de Microsoft Store una vez al iniciarse; no hay comprobaciones periódicas. Comprar en Microsoft Store no surte efecto mientras MouseFix está abierto; reinícialo para recuperar el filtrado. Esa API del sistema puede usar la red, pero no lleva datos del ratón. Un navegador o una app de correo solo se abren cuando eliges un enlace de Store o de email. En la ventana About, **Buy in store** aparece solo mientras la licencia está en prueba o caducada.

Las versiones Release no llevan código de registro.

## Licencia

MIT License. Original de [marvinlehmann](https://github.com/marvinlehmann); ahora mantenido por Hank Li ([matreshka15](https://github.com/matreshka15)).

Si algo falla, escribe a [matreshka999@icloud.com](mailto:matreshka999@icloud.com). El botón **Email feedback** de la ventana About abre un correo dirigido a esa misma bandeja. Incluye el modelo de ratón, la versión de Windows y el umbral que usaste para que se pueda reproducir.

El [repositorio de GitHub](https://github.com/matreshka15/MouseFix) y [Releases](https://github.com/matreshka15/MouseFix/releases) siguen disponibles para el código y versiones antiguas.
