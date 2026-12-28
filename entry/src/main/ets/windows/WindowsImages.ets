export interface WindowsEdition {
  index: string;
  id: string;
  name: string;
  language: string;
}

const locales: Map<string, string> = new Map<string, string>([
  ['zh-cn', '简体中文'], ['zh-hans', '简体中文'], ['zh-tw', '繁體中文'], ['zh-hk', '繁體中文'],
  ['en-us', '英语（美国）'], ['en-gb', '英语（英国）'], ['ja-jp', '日语'], ['ko-kr', '韩语'],
  ['fr-fr', '法语'], ['de-de', '德语'], ['es-es', '西班牙语']
]);

export function windowsEditions(text: string): WindowsEdition[] {
  const editions: WindowsEdition[] = [];
  for (const line of text.split(/\r?\n/)) {
    const fields = line.split('\t');
    if (fields.length !== 7 || !/^[1-9]\d*$/.test(fields[0]) || fields[4] !== '12' ||
      !/^\d+$/.test(fields[5]) || Number(fields[5]) < 22000 || (fields[6] !== '' && fields[6] !== 'Client')) continue;
    const name = fields[2].trim() || fields[1].trim() || 'Windows 11';
    editions.push({ index: fields[0], id: fields[1], name: name, language: fields[3] });
  }
  return editions;
}

export function editionLabel(edition: WindowsEdition): string {
  const language = locales.get(edition.language.toLowerCase()) ?? edition.language;
  return language ? edition.name + ' · ' + language : edition.name;
}
