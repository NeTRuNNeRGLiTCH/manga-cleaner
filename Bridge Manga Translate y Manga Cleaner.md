# Investigación: puente entre Manga Cleaner y Manga Translate

## Alcance y conclusión

Este documento comenzó como investigación de cómo enviar desde Manga Translate Studio un guion compatible con Manga Cleaner Studio sin quitar la exportación TXT existente. La sección final registra la primera implementación aplicada en ambas aplicaciones.

La idea es viable. Para el volumen de datos de un guion TXT, conviene usar comunicación local entre procesos (IPC) y enviar el texto generado por la aplicación. El alcance es estrictamente local: Manga Translate y Manga Cleaner estarán abiertos al mismo tiempo en la misma computadora. No se enviará nada por Internet ni a una red local o remota. No hace falta compartir memoria RAM directamente. En PySide6, `QLocalServer` y `QLocalSocket` ofrecen una vía local que en Windows usa una named pipe y en Unix un socket de dominio local. Esto evita un servidor web, puertos de red y archivos temporales como mecanismo de transporte.

## Qué hace hoy cada aplicación

### Manga Translate Studio

Versión observada en el código: **1.7.1**.

- La ventana de exportación ofrece el formato `TXT (Manga Cleaner)`.
- El flujo está en `src/frontend/main_window.py`, en `on_export_text()` y `_export_manga_cleaner_script()`.
- El formato usa `TranslationScriptEngine.generate_template()` y luego sincroniza el archivo con los diálogos de las páginas mediante `sync_full_script_file()`.
- El resultado se guarda como TXT UTF-8 mediante el selector de archivo. No se encontró un canal existente de comunicación entre Manga Translate y Manga Cleaner.
- El archivo de salida es el guion completo que debe conservarse como exportación normal.

### Manga Cleaner

Versión observada en el código: **3.4.4 BETA 1**.

- El importador está en `src/backend/translator.py`.
- `import_script_from_path()` lee el TXT y lo procesa con `TranslationScriptEngine.parse_script()`.
- Después resuelve las páginas con `_resolve_entries_to_paths()`, usando la opción de asociar páginas por nombre entre corchetes o, según la configuración, por orden.
- Finalmente, `queue_script_across_project()` coloca los diálogos pendientes en las páginas. La opción de reemplazo determina si se sustituyen las capas pendientes existentes.
- El panel informa los elementos asociados y los que no encontraron página.

El formato compartido ya existe; el puente debería reutilizarlo, no crear un segundo formato de guion.

## Experiencia propuesta

1. En Manga Translate, el usuario elige el formato **TXT (Manga Cleaner)**.
2. La exportación conserva su comportamiento actual: el usuario guarda el TXT donde quiera.
3. Como acción adicional, Manga Translate ofrece **Enviar a Manga Cleaner**. Se puede presentar como una casilla o botón separado del guardado para que el usuario decida si quiere ambas acciones.
4. Manga Translate envía el contenido final del TXT guardado al Cleaner que esté escuchando.
5. Manga Cleaner muestra una confirmación antes de importar. Debe indicar que el contenido provino de Manga Translate, mostrar el nombre de serie/capítulo o del archivo y resumir cuántas páginas y líneas se asociarán.
6. La confirmación muestra las reglas efectivas: asociación por nombre de archivo o por orden, y reemplazo o conservación de las capas pendientes existentes. Puede ofrecer cambiar esas opciones para esta importación.
7. **Importar** ejecuta el importador habitual. **Cancelar** no cambia ninguna página ni cola.

Un aviso razonable podría decir: “Manga Translate Studio envió un guion. Se asociarán N páginas y M diálogos. Se usará [regla] y [reemplazo/anexado]. ¿Deseas importarlo?” El aviso también debe advertir si existen entradas sin página asociada.

## Arquitectura recomendada

### Receptor en Manga Cleaner

- Iniciar un `QLocalServer` cuando la aplicación esté lista y mantenerlo durante su sesión.
- Usar un nombre de endpoint fijo, con ámbito por usuario y claramente identificado como Manga Cleaner. En Windows, restringir el acceso al usuario actual cuando la configuración de Qt lo permita.
- Recibir el mensaje de forma asíncrona en el ciclo de eventos de Qt; no bloquear la interfaz esperando datos.
- Validar versión de protocolo, identificador de solicitud, tipo de mensaje, contenido, tamaño máximo y estructura antes de mostrar la confirmación.
- Encolar la solicitud en el hilo de interfaz y abrir el diálogo de confirmación allí.
- Si no hay proyecto con imágenes cargado, informar que primero debe abrirse un proyecto y descartar la importación recibida sin alterar datos.

### Mensaje

Usar UTF-8 y JSON con un esquema pequeño y versionado, por ejemplo:

```json
{
  "protocol": 1,
  "request_id": "identificador-unico",
  "action": "import_translation_script",
  "source_app": "Manga Translate Studio",
  "suggested_name": "Serie - Capítulo 12.txt",
  "series": "Serie",
  "chapter": "12",
  "script": "<translation> ... </translation>"
}
```

El texto completo del guion es el dato principal. No enviar imágenes, credenciales, claves de API ni rutas absolutas del equipo. La ruta no es necesaria para importar. El límite máximo debe acordarse e imponerse en ambos lados; por ejemplo, unos pocos MiB, dado que el payload es texto. El formato de trama debe delimitar mensajes correctamente (longitud prefijada o JSON terminado en salto de línea con escape correcto), ya que una lectura de socket puede entregar un mensaje en varios fragmentos.

### Reutilización del importador

Al recibir un guion, el diálogo de confirmación debe incluir las dos opciones de importación que también existen en el panel de Cleaner: asociar por nombre de archivo entre corchetes y reemplazar capas pendientes. Sus valores iniciales reflejan las casillas actuales del panel, pero los cambios en ese diálogo son locales a la importación recibida y no modifican las preferencias del panel. Al alternar asociación por nombre/orden se recalculan los conteos y las páginas sin asociar antes de confirmar. Cancelar no modifica el proyecto.

Separar el paso de lectura del archivo del procesamiento del texto en Cleaner, con una función interna equivalente a:

```python
import_script_text(raw_text, display_name, source_path=None)
```

El importador de disco leería el archivo y llamaría a esa función; el receptor IPC llamaría a la misma función después de validar y recibir el mensaje. Así se comparte exactamente el parseo, la asociación por nombre/orden, la política de reemplazo y la actualización de la cola. No duplicar esas reglas en el puente.

Para solicitudes IPC, `source_path` puede quedar vacío y `display_name` mostrar el nombre sugerido por Manga Translate. El estado de origen puede presentarse como “Recibido de Manga Translate”.

### Envío desde Manga Translate

- Añadir la acción de envío solamente al formato `TXT (Manga Cleaner)`.
- Generar y guardar el TXT con el flujo existente. Luego leer o reutilizar el texto final ya sincronizado y enviarlo al socket local. Enviar exactamente el mismo contenido que se guardó evita diferencias entre archivo y puente.
- Si Manga Cleaner no está abierto o no acepta conexiones, conservar el TXT y comunicar que el envío no se completó. Nunca presentar un fallo del puente como fallo de la exportación guardada.
- Usar un tiempo de espera finito y un identificador único por envío.

## Confirmación, respuesta y casos límite

- La primera respuesta del Cleaner debe distinguir **mensaje recibido** de **guion importado**. La recepción solo indica que el aviso puede mostrarse; el usuario todavía puede cancelar.
- Si se desea confirmar el resultado final, Cleaner puede enviar un segundo estado después de aceptar o cancelar, con conteos asociados/no asociados. No es necesario para la primera versión.
- Rechazar JSON inválido, protocolo no compatible, mensajes truncados, duplicados y payloads por encima del límite.
- Si se recibe otra solicitud mientras el diálogo está abierto, mantenerla en cola o rechazarla con un estado explícito; no reemplazar silenciosamente el primer guion.
- Definir el comportamiento cuando hay varias instancias de Cleaner. Para la primera versión, lo más seguro es permitir una instancia receptora y comunicar claramente si ya existe otra. No enviar silenciosamente al proyecto equivocado.
- Al cancelar, no cambiar la selección de página, las capas existentes, la cola de diálogos ni el archivo TXT.
- El botón actual de vaciar diálogos pendientes debe conservar su alcance actual; recibir un guion no debe invocarlo automáticamente.

## Por qué no usar memoria compartida ni una carpeta vigilada

El texto del guion es pequeño y se envía una sola vez por acción. Un socket local aporta entrega explícita, validación, confirmación y manejo de errores con menos coordinación que memoria compartida. Una carpeta vigilada requeriría decidir cuándo un archivo está completo, evitar reimportaciones, elegir la carpeta y limpiar archivos temporales. Se puede mantener el TXT como respaldo, pero no usarlo como señal automática del puente.

## Plan de implementación cuando se autorice

1. **Manga Cleaner:** extraer el procesamiento común a una función que acepte texto; añadir el receptor local; preparar el diálogo de confirmación reutilizando las opciones actuales de asociación y reemplazo.
2. **Manga Translate:** añadir el envío optativo al final de la exportación TXT de Manga Cleaner; conservar siempre la opción de guardar solamente el archivo.
3. **Validación funcional:** probar ambas aplicaciones abiertas/cerradas, asociación por nombre y por orden, reemplazo y anexado, cancelar, páginas sin coincidencia, mensaje duplicado o inválido, texto Unicode y más de una instancia.
4. **Distribución:** verificar el endpoint y el comportamiento en las versiones empaquetadas de Windows, no solo ejecutando desde Python.

## Criterios de aceptación

- El TXT existente sigue generándose igual y puede guardarse sin tener Manga Cleaner abierto.
- El envío no modifica el proyecto hasta que el usuario confirme.
- Confirmar usa el mismo parser y las mismas reglas que importar ese TXT desde disco.
- Cancelar no cambia el estado del proyecto.
- El usuario ve qué regla de asociación y qué política de reemplazo se aplicarán antes de aceptar.
- Los errores de conexión o protocolo no pierden el TXT exportado.
- No se envían rutas privadas, imágenes ni credenciales.

## Referencias técnicas

- [PySide6: QLocalServer](https://doc.qt.io/qtforpython-6/PySide6/QtNetwork/QLocalServer.html)
- [PySide6: QLocalSocket](https://doc.qt.io/qtforpython-6/PySide6/QtNetwork/QLocalSocket.html)
- [Qt: Inter-process communication](https://doc.qt.io/qtforpython-6/overviews/qtdoc-ipc-overview.html)
## Filtro de origen y contenido autorizado

La recepción IPC debe aceptar únicamente solicitudes que cumplan **todas** estas condiciones; que los datos lleguen por RAM/socket no los vuelve confiables por sí mismos.

1. El endpoint local pertenece a Manga Cleaner y solo es accesible para el usuario local autorizado, mediante las opciones de permisos de `QLocalServer` disponibles en cada plataforma.
2. El mensaje declara exactamente `source_app: "Manga Translate Studio"`, `action: "import_translation_script"`, `format: "manga_cleaner_txt"` y una versión de protocolo admitida.
3. El cuerpo contiene un campo `script` de tipo texto UTF-8. No se aceptan adjuntos, rutas, bloques binarios ni órdenes para abrir archivos.
4. El texto está dentro del límite de tamaño y el parser reconoce la estructura de guion de Manga Cleaner (`<translation>`, entradas de página y líneas de diálogo). Una extensión declarada como TXT no basta para considerar válido el contenido.
5. La autenticación, vigencia y unicidad de la solicitud se validan antes de mostrar el diálogo de importación.

### Firma propuesta

Usar un identificador fijo de aplicación y una firma HMAC-SHA-256 codificada como 64 caracteres hexadecimales:

```json
{
  "source_app": "Manga Translate Studio",
  "action": "import_translation_script",
  "format": "manga_cleaner_txt",
  "protocol": 1,
  "request_id": "uuid",
  "created_at": 1797350400,
  "script": "<translation> ... </translation>",
  "signature": "64 caracteres hexadecimales"
}
```

La firma debe calcularse sobre una representación canónica de los campos relevantes, incluyendo como mínimo protocolo, acción, formato, identificador, fecha y contenido completo del guion. Cleaner vuelve a calcularla y la compara de forma segura antes de aceptar el mensaje. Una firma HMAC de longitud fija ofrece integridad y comprueba que el emisor conoce la clave compartida; no se debe calcular un SHA-256 simple solo sobre el nombre del proceso o una constante pública.

**Límite de seguridad:** un nombre de proceso no demuestra identidad; otro programa puede declararlo. Un hash fijo incrustado en ambos ejecutables tampoco es un secreto fuerte: quien inspeccione o copie los binarios podría extraerlo. Para este puente local puede funcionar como filtro contra mensajes accidentales o clientes no implementados para el protocolo, pero no como protección contra malware que se ejecute con la misma cuenta. La restricción del endpoint al usuario local, HMAC, caducidad y detección de repetición forman capas complementarias. Si se requiere resistencia ante análisis del ejecutable, habrá que añadir emparejamiento/clave protegida por el sistema operativo; no se debe prometer esa garantía con una clave constante.

### Rechazo y respuesta

- Rechazar y cerrar la solicitud si falla cualquiera de los campos obligatorios, la firma, el formato, la vigencia, el límite de tamaño o la estructura del guion.
- Incluir una tolerancia de reloj pequeña y marcar `request_id` como consumido para que no se pueda repetir el mismo mensaje durante la sesión. Definir también un límite temporal de solicitudes duplicadas después de reiniciar.
- No mostrar contenido ni importarlo antes de completar validación. Para fallos, informar un motivo general al emisor y registrar en Cleaner solo el tipo de rechazo; evitar volcar el guion completo a logs.
- Un mensaje válido pasa a la confirmación descrita arriba. La firma solo autoriza a **presentar la solicitud**, no importa automáticamente: el usuario todavía debe confirmar.
- Si se necesita impedir transferir cualquier otra cosa, el esquema no debe incluir campos de archivo. El puente solo lleva texto TXT; Cleaner valida el texto con su parser y no recibe un archivo físico por el socket.

La clave compartida y su ciclo de vida deben definirse durante la implementación. No reutilizar credenciales de proveedores de IA, claves API ni archivos de configuración personales de Manga Translate. Mantener nombres de configuración separados de los de Manga Cleaner cuando ambos programas compartan carpeta.


## Opción de escucha en Manga Cleaner

Añadir en el panel de traducción una casilla opcional, con texto provisional **“Escuchar a Manga Translate Studio”**. Su objetivo es que el usuario pueda dejar Cleaner en modo solitario cuando no quiera recibir guiones.

- Estado predeterminado: desactivado, para que Cleaner arranque sin abrir el endpoint IPC.
- Al activarlo: Cleaner inicia `QLocalServer` y queda disponible mientras la opción siga activa.
- Al desactivarlo: Cleaner cierra el servidor y las conexiones pendientes; desde ese momento no recibe nuevas solicitudes.
- Si el usuario desactiva la escucha mientras una solicitud está esperando confirmación, cancelar esa solicitud sin modificar el proyecto.
- La preferencia puede persistirse en la configuración propia de Cleaner si se desea, usando nombres `MC_` para evitar colisiones con Manga Translate. No persistir rutas ni credenciales del otro programa.
- La interfaz debe mostrar el estado con claridad (por ejemplo, “Escucha desactivada” / “Escuchando a Manga Translate”) y localizar el texto en inglés y español cuando se implemente.

El socket local inactivo tiene un coste despreciable de recursos; cerrar la escucha sirve sobre todo para dar control, reducir superficie de recepción y hacer evidente el modo solitario. La casilla no debe iniciar ni cerrar Manga Translate: solo controla el receptor de Cleaner.

## Acciones de salida en Manga Translate

En el diálogo de exportación del formato **TXT (Manga Cleaner)**, ofrecer tres opciones mutuamente excluyentes:

- **Ambos**: guardar la planilla TXT en la carpeta elegida y enviar el mismo contenido a Cleaner. El envío se intenta después de guardar; si falla, el TXT queda disponible.
- **Enviar a Manga Cleaner**: enviar el contenido directamente por el IPC, sin crear un TXT en disco.
- **Exportar a TXT**: guardar la planilla con el texto como hasta ahora, sin intentar conectar con Cleaner.

La opción debe ser explícita (por ejemplo, un grupo de selección de una opción) y no una casilla ambigua. El botón principal puede cambiar según la opción, o mantenerse como **Continuar** con un resumen de la acción elegida.

Si se elige **Enviar a Manga Cleaner** y Cleaner no está abierto o la escucha está desactivada, mostrar un error claro y permitir volver a elegir **Ambos** o **Exportar a TXT**. No informar éxito, no cambiar la selección silenciosamente y no descartar el contenido de la sesión. Para **Ambos**, informar por separado que el TXT sí se guardó pero el envío no se completó.

Las tres opciones deben usar el mismo texto final generado para `TXT (Manga Cleaner)`; solo cambia el destino. Las opciones de exportación de otros formatos no necesitan estos destinos.

### Distribución del diálogo para TXT (Manga Cleaner)

Al seleccionar **TXT (Manga Cleaner)**, simplificar el diálogo ocultando los controles que no aplican a este formato:

- El grupo **Contenido** con Original / Traducción / Ambos.
- Las casillas **Incluir subtexto** e **Incluir significado de efectos de sonido**.

En el espacio liberado, mostrar las tres opciones de destino propuestas (**Ambos**, **Enviar a Manga Cleaner**, **Exportar a TXT**) como selección única. Mantener visible la fila **Carpeta de destino**, en la misma zona del diálogo, para conservar acceso rápido a la ruta cuando se elija guardar el TXT o realizar ambas acciones. En modo de solo envío, la ruta queda visible pero no se utiliza.

Al cambiar a TXT normal o Word, restaurar la visibilidad y el comportamiento actual de los controles existentes. El cambio es contextual al formato Manga Cleaner y no debe alterar la lógica de exportación de los otros formatos.

## Primera implementación aplicada

- **Manga Cleaner:** se agregó la casilla **Escuchar a Manga Translate Studio**, apagada por defecto y con preferencia en `cache/MC_bridge_settings.json`. Al activarla, inicia un receptor local Qt; al desactivarla o cerrar la aplicación, lo detiene. Si la preferencia quedó activada, el receptor se restaura al arrancar Cleaner aunque el panel de traducción siga oculto.
- **Filtro de entrada:** solo se aceptan solicitudes JSON con emisor, acción, formato TXT de Manga Cleaner, versión de protocolo, nombre .txt, guion textual dentro del límite de 5 MiB, fecha reciente e HMAC-SHA-256 válido. Se rechazan solicitudes repetidas durante la sesión.
- **Confirmación:** Cleaner presenta serie, capítulo, nombre, conteo de páginas/líneas, regla de asociación, modo de reemplazo/anexado y páginas no asociadas. Cancelar no modifica el proyecto. Aceptar llama al mismo procesamiento de texto, asociación y encolado del importador de disco.
- **Manga Translate:** el diálogo Manga Cleaner TXT ahora oculta Contenido y las dos opciones de subtexto/efectos; conserva visible la carpeta y presenta selección única: **Ambos**, **Enviar a Manga Cleaner** o **Exportar solo TXT**.
- **Contenido idéntico:** el exportador genera el guion completo una sola vez en memoria. Guardar escribe ese contenido; enviar transmite ese mismo texto. **Enviar** no guarda archivo. Si falla la conexión, se ofrece guardar el TXT; **Ambos** conserva el archivo y reporta por separado si falla el envío.
- **Protocolo:** ambas aplicaciones usan el mismo endpoint local y la misma clave HMAC fija. El HMAC sirve de filtro de protocolo e integridad para este uso local, no certifica identidad frente a otro proceso hostil que pueda inspeccionar los ejecutables. No se usa Internet ni se transmiten rutas, imágenes o credenciales.
- **Verificación:** se validó la sintaxis JSON de los catálogos EN/ES. La compilación Python no pudo ejecutarse en el entorno de edición porque Windows bloqueó el inicio de los intérpretes de los repositorios. Queda pendiente probar el flujo interactivo con ambas ventanas de desarrollo abiertas.
